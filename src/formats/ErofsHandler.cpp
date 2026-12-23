// ErofsHandler.cpp -- 7zfm-qt: EROFS images (Android's read-only system
// partitions, container and live images), after the on-disk format header
// and lib/ of erofs-utils (dual GPL-2.0+ or MIT; used here under the MIT
// license, see LICENSE.erofs-utils).
//
// All of the layout is read: plain, inline tails, chunks with holes, and
// files compressed with LZ4, LZMA (MicroLZMA), Deflate or Zstandard, in
// both index forms, with big clusters, inlined tails, fragments kept in the
// packed inode, and deduplicated (partially used) clusters; also the newer
// extent maps and compressed metadata. Data on a second device isn't in the
// image: such files give "unavailable data".
//
// A file's block map is read when the file is (LoadPieces), as it is long
// for big files.

#include "Common/ComTry.h"
#include "Common/MyBuffer.h"

#include "Windows/PropVariantUtils.h"
#include "Windows/TimeUtils.h"

#include "7zip/Common/RegisterArc.h"
#include "7zip/Common/StreamUtils.h"

#include "common/ItemArchive.h"

#include <lz4.h>
#include <zlib.h>
#include <zstd.h>

#include <string.h>
#include <unordered_set>
#include <vector>

using namespace NWindows;

namespace NArchive {
namespace NErofs {

using namespace NItemArc;

static const UInt32 kSuperOffset = 1024;
static const UInt32 kSuperSize = 128;
static const Byte k_Signature[] = { 0xE2, 0xE1, 0xF5, 0xE0 };

enum
{
  kCompat_SbChecksum = 1,

  kIncompat_Lz4ZeroPadding = 1 << 0,
  kIncompat_ComprCfgs = 1 << 1,
  kIncompat_DeviceTable = 1 << 3,      // or a second algorithm in a file
  kIncompat_Fragments = 1 << 5,
  kIncompat_48Bit = 1 << 7,
  kIncompat_Metabox = 1 << 8,
  kIncompat_All = (1 << 9) - 1
};

enum
{
  kLayout_Plain,
  kLayout_CompressedFull,
  kLayout_Inline,
  kLayout_CompressedCompact,
  kLayout_Chunks
};

enum
{
  kAdvise_Compacted2B = 1,     // compact indexes
  kAdvise_Extents = 1,         // full indexes
  kAdvise_BigCluster1 = 2,
  kAdvise_BigCluster2 = 4,
  kAdvise_InlineTail = 8,
  kAdvise_Interlaced = 0x10,
  kAdvise_Fragment = 0x20
};

enum { kType_Plain, kType_Head1, kType_NonHead, kType_Head2 };

enum
{
  kAlg_Lz4,
  kAlg_Lzma,
  kAlg_Deflate,
  kAlg_Zstd,
  kAlg_NumMax,
  kAlg_Interlaced = 0x10
};

// CPiece::Aux of a compressed piece: the algorithm, then these
static const UInt64 kAux_Partial = 1 << 8;    // the cluster unpacks to more than the piece
static const unsigned kAux_OffsetShift = 16;  // interlaced: the piece's offset in its block

static const UInt32 kCblkCnt = 1 << 11;
static const UInt64 kNidMetabox = (UInt64)1 << 63;
static const UInt32 kMaxClusterSize = 1 << 20;
static const UInt32 kMaxUnpackedCluster = 12 << 20;
static const UInt64 kMaxFileSize = (UInt64)1 << 60;
static const unsigned kMaxPathLen = 1 << 13;

// CPiece::Stream
enum { kStream_Image, kStream_Packed, kStream_Metabox, kStream_OtherDevice };

static const UInt32 S_IFMT_ = 0xF000, S_IFDIR_ = 0x4000, S_IFREG_ = 0x8000, S_IFLNK_ = 0xA000;

struct CInode
{
  UInt64 Nid;
  UInt64 Size;
  UInt64 End;         // where its xattrs end, and its map or inline data starts
  UInt64 StartBlock;
  UInt32 Union;       // i_u, raw
  UInt32 Mode;
  UInt32 Uid;
  UInt32 Gid;
  UInt32 NumLinks;
  UInt32 MTimeNs;
  Int64 MTime;
  Byte Layout;
  bool NoStart;       // plain, and all of it a hole

  bool InMetabox() const { return (Nid & kNidMetabox) != 0; }
  bool IsDir() const { return (Mode & S_IFMT_) == S_IFDIR_; }
  bool IsLink() const { return (Mode & S_IFMT_) == S_IFLNK_; }
  bool HasData() const { return IsDir() || IsLink() || (Mode & S_IFMT_) == S_IFREG_; }
  bool IsCompressed() const { return Layout == kLayout_CompressedFull || Layout == kLayout_CompressedCompact; }
};

struct CDevice
{
  UInt64 Start;       // in the image's address space, in bytes; 0: none
  UInt64 Size;
};

// what one entry of a compression index says
struct CCluster
{
  UInt32 Type;
  UInt32 Offset;        // where in the logical cluster the extent starts
  UInt32 NumBlocks;     // NonHead: the compressed size of its extent, if it says
  UInt64 Block;         // Head
  bool PartialRef;
  UInt64 NextPack;      // where inline data would follow
};

class CHandler Z7_final: public CHandlerBase
{
  std::vector<CInode> _inodes;        // CItem::Aux is an index
  std::vector<CDevice> _devices;
  CItem _packedItem;
  CItem _metaItem;

  UInt64 _fileSize;
  UInt64 _metaStart;
  Int64 _epoch;
  UInt32 _fixedNs;
  UInt32 _incompat;
  UInt32 _algs;
  unsigned _blockBits;
  bool _zeroPadding;

  // metadata is read in small steps: a direct-mapped cache of 4 KB lines
  enum { kLineBits = 12, kNumLines = 512 };
  CByteBuffer _cache;
  std::vector<UInt64> _cacheTags;     // line number * 2 + metabox, + 1; 0: none
  std::vector<UInt32> _cacheSizes;

  UInt32 BlockSize() const { return (UInt32)1 << _blockBits; }

  HRESULT ReadMeta(bool metabox, UInt64 pos, void *data, size_t size);
  HRESULT ReadInode(UInt64 nid, CInode &inode);
  bool AddStored(CItem &item, UInt64 pos, UInt64 size, UInt32 device);
  void AddHole(CItem &item, UInt64 size);
  HRESULT AddFlat(const CInode &inode, CItem &item);
  HRESULT AddChunks(const CInode &inode, CItem &item);
  bool AddCluster(CItem &item, UInt64 la, UInt64 size, UInt64 pos, UInt64 packSize,
      unsigned alg, bool partial, UInt32 stream);
  HRESULT ReadCluster(const CInode &inode, UInt64 index, unsigned clusterBits, UInt32 advise, CCluster &c);
  HRESULT AddExtents(const CInode &inode, UInt32 advise, unsigned clusterBits, UInt64 numExtents, CItem &item);
  HRESULT AddCompressed(const CInode &inode, CItem &item);
  HRESULT AddPieces(const CInode &inode, CItem &item);
  HRESULT ReadLink(const CInode &inode, UString &target);
  void SetMethod(const CInode &inode, CItem &item);
  HRESULT ReadDir(const CInode &dir, const UString &prefix, std::vector<unsigned> &dirs);

  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
  void Close2() Z7_override
  {
    _inodes.clear();
    _devices.clear();
    _packedItem = CItem();
    _metaItem = CItem();
    _cache.Free();
    _cacheTags.clear();
    _cacheSizes.clear();
  }
  HRESULT LoadPieces(unsigned index) Z7_override;
  void GetPropList(const Byte *&props, UInt32 &num) const Z7_override;
  void GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop) Z7_override;
public:
  HRESULT DecodePiece(const CItem &item, const CPiece &piece, CByteBuffer &packed, Byte *dest) Z7_override;
};

// ---------- metadata ----------

HRESULT CHandler::ReadMeta(bool metabox, UInt64 pos, void *data, size_t size)
{
  IInStream *stream = metabox ?
      (_extraStreams.IsEmpty() ? NULL : (IInStream *)_extraStreams[kStream_Metabox - 1]) :
      (IInStream *)_stream;
  if (!stream || pos > kMaxFileSize)
    return S_FALSE;
  while (size != 0)
  {
    const UInt64 line = pos >> kLineBits;
    const UInt64 tag = line * 2 + (metabox ? 1 : 0) + 1;
    const unsigned slot = (unsigned)(tag % kNumLines);
    Byte *p = (Byte *)_cache + ((size_t)slot << kLineBits);
    if (_cacheTags[slot] != tag)
    {
      _cacheTags[slot] = 0;
      RINOK(InStream_SeekSet(stream, line << kLineBits))
      size_t got = (size_t)1 << kLineBits;
      const HRESULT r = ReadStream(stream, p, &got);
      if (r != S_OK)
        return metabox ? S_FALSE : r;
      _cacheSizes[slot] = (UInt32)got;
      _cacheTags[slot] = tag;
    }
    const size_t offset = (size_t)pos & (((size_t)1 << kLineBits) - 1);
    if (offset >= _cacheSizes[slot])
      return S_FALSE;
    const size_t n = MyMin(size, (size_t)_cacheSizes[slot] - offset);
    memcpy(data, p + offset, n);
    data = (Byte *)data + n;
    pos += n;
    size -= n;
  }
  return S_OK;
}

HRESULT CHandler::ReadInode(UInt64 nid, CInode &inode)
{
  if ((nid & ~kNidMetabox) >> 50 != 0)
    return S_FALSE;
  inode.Nid = nid;
  const UInt64 pos = (inode.InMetabox() ? 0 : _metaStart) + ((nid & ~kNidMetabox) << 5);
  Byte p[64];
  RINOK(ReadMeta(inode.InMetabox(), pos, p, 32))
  const UInt32 format = GetUi16(p);
  if ((format & ~(UInt32)0x1F) != 0)
    return S_FALSE;
  inode.Layout = (Byte)((format >> 1) & 7);
  if (inode.Layout > kLayout_Chunks)
    return S_FALSE;
  const UInt32 xattrCount = GetUi16(p + 2);
  const UInt32 xattrSize = xattrCount == 0 ? 0 : 12 + 4 * (xattrCount - 1);
  inode.Mode = GetUi16(p + 4);
  inode.Union = GetUi32(p + 16);
  UInt32 startHigh = GetUi16(p + 6);
  UInt32 inodeSize = 32;
  if (format & 1)
  {
    inodeSize = 64;
    RINOK(ReadMeta(inode.InMetabox(), pos + 32, p + 32, 32))
    inode.Size = GetUi64(p + 8);
    inode.Uid = GetUi32(p + 24);
    inode.Gid = GetUi32(p + 28);
    inode.MTime = (Int64)GetUi64(p + 32);
    inode.MTimeNs = GetUi32(p + 40);
    inode.NumLinks = GetUi32(p + 44);
  }
  else
  {
    inode.Size = GetUi32(p + 8);
    inode.MTime = (Int64)((UInt64)_epoch + GetUi32(p + 12));
    inode.MTimeNs = _fixedNs;
    inode.Uid = GetUi16(p + 24);
    inode.Gid = GetUi16(p + 26);
    if (!inode.IsDir() && (format & 0x10) != 0)
      inode.NumLinks = 1;
    else
    {
      inode.NumLinks = startHigh;
      startHigh = 0;
    }
  }
  if (inode.Size > kMaxFileSize)
    return S_FALSE;
  inode.End = pos + inodeSize + xattrSize;
  inode.StartBlock = inode.Union | ((UInt64)startHigh << 32);
  inode.NoStart = inode.Union == 0xFFFFFFFF && (startHigh == 0 || startHigh == 0xFFFF);
  return S_OK;
}

// ---------- block maps ----------

void CHandler::AddHole(CItem &item, UInt64 size)
{
  if (size != 0)
    item.AddPiece(0, 0, size, kMethod_Zero);
}

// (device) 0: the image, or another device by address
bool CHandler::AddStored(CItem &item, UInt64 pos, UInt64 size, UInt32 device)
{
  if (size == 0)
    return true;
  if (pos > kMaxFileSize)
    return false;
  UInt32 stream = kStream_Image;
  if (device != 0)
  {
    if (device > _devices.size())
      return false;
    stream = kStream_OtherDevice;
  }
  else
    for (const CDevice &d: _devices)
      if (d.Start != 0 && pos >= d.Start && pos - d.Start < d.Size)
        stream = kStream_OtherDevice;
  if (!item.Pieces.IsEmpty())
  {
    CPiece &last = item.Pieces.Back();
    if (last.Method == kMethod_Stored && last.Stream == stream && last.Offset + last.Size == pos)
    {
      last.Size += size;
      last.PackSize += size;
      item.Size += size;
      return true;
    }
  }
  item.AddPiece(pos, size, size, kMethod_Stored, 0, stream);
  return true;
}

HRESULT CHandler::AddFlat(const CInode &inode, CItem &item)
{
  if (inode.Size == 0)
    return S_OK;
  if (inode.Layout == kLayout_Plain)
  {
    if (inode.NoStart)
      AddHole(item, inode.Size);
    else if (!AddStored(item, inode.StartBlock << _blockBits, inode.Size, 0))
      return S_FALSE;
    return S_OK;
  }
  // the last block, or the part of it that is used, follows the inode
  const UInt64 blocks = ((inode.Size - 1) >> _blockBits) << _blockBits;
  const UInt32 tail = (UInt32)(inode.Size - blocks);
  if ((inode.End & (BlockSize() - 1)) + tail > BlockSize())
    return S_FALSE;
  if (!AddStored(item, inode.StartBlock << _blockBits, blocks, 0))
    return S_FALSE;
  item.AddPiece(inode.End, tail, tail, kMethod_Stored, 0, inode.InMetabox() ? kStream_Metabox : kStream_Image);
  return S_OK;
}

HRESULT CHandler::AddChunks(const CInode &inode, CItem &item)
{
  const UInt32 format = inode.Union & 0xFFFF;
  if ((format & ~(UInt32)0x7F) != 0)
    return S_FALSE;
  const unsigned chunkBits = _blockBits + (format & 0x1F);
  const bool indexes = (format & 0x20) != 0;
  const bool is48 = (format & 0x40) != 0;
  const unsigned unit = indexes ? 8 : 4;
  UInt64 pos = (inode.End + unit - 1) & ~(UInt64)(unit - 1);
  for (UInt64 la = 0; la < inode.Size; pos += unit)
  {
    const UInt64 size = MyMin((UInt64)1 << chunkBits, inode.Size - la);
    Byte p[8];
    RINOK(ReadMeta(inode.InMetabox(), pos, p, unit))
    UInt64 block;
    UInt32 device = 0;
    bool hole;
    if (indexes)
    {
      block = GetUi32(p + 4);
      hole = block == 0xFFFFFFFF;
      if (is48)
      {
        const UInt32 high = GetUi16(p);
        block |= (UInt64)high << 32;
        hole = hole && high == 0xFFFF;
      }
      UInt32 mask = 1;
      while (mask < _devices.size() + 1)
        mask <<= 1;
      device = GetUi16(p + 2) & (mask - 1);
    }
    else
    {
      block = GetUi32(p);
      hole = block == 0xFFFFFFFF;
    }
    if (hole)
      AddHole(item, size);
    else if (!AddStored(item, block << _blockBits, size, device))
      return S_FALSE;
    la += size;
  }
  return S_OK;
}

bool CHandler::AddCluster(CItem &item, UInt64 la, UInt64 size, UInt64 pos, UInt64 packSize,
    unsigned alg, bool partial, UInt32 stream)
{
  if (packSize == 0 || packSize > kMaxClusterSize || size == 0 || size > kMaxUnpackedCluster
      || pos > kMaxFileSize)
    return false;
  UInt64 aux = alg;
  if (alg == kAlg_Interlaced)
  {
    if (size > packSize)
      return false;
    aux |= (la & (BlockSize() - 1)) << kAux_OffsetShift;
  }
  else if (alg >= kAlg_NumMax)
    return false;
  if (partial)
    aux |= kAux_Partial;
  if (stream == kStream_Image)
    for (const CDevice &d: _devices)
      if (d.Start != 0 && pos >= d.Start && pos - d.Start < d.Size)
        stream = kStream_OtherDevice;
  item.AddPiece(pos, packSize, size, kMethod_Custom, aux, stream);
  return true;
}

static UInt32 PackedBits(const Byte *pack, unsigned pos, unsigned lowBits, UInt32 &type)
{
  const UInt32 v = GetUi32(pack + pos / 8) >> (pos & 7);
  type = (v >> lowBits) & 3;
  return v & (((UInt32)1 << lowBits) - 1);
}

HRESULT CHandler::ReadCluster(const CInode &inode, UInt64 index, unsigned clusterBits, UInt32 advise, CCluster &c)
{
  const bool big = (advise & (kAdvise_BigCluster1 | kAdvise_BigCluster2)) != 0;
  c.NumBlocks = 0;
  c.Block = 0;
  c.Offset = 0;
  c.PartialRef = false;
  const UInt64 header = (inode.End + 7) & ~(UInt64)7;

  if (inode.Layout == kLayout_CompressedFull)
  {
    const UInt64 pos = header + 16 + index * 8;
    Byte p[8];
    RINOK(ReadMeta(inode.InMetabox(), pos, p, 8))
    c.NextPack = pos + 8;
    const UInt32 a = GetUi16(p);
    c.Type = a & 3;
    if (c.Type == kType_NonHead)
    {
      const UInt32 delta = GetUi16(p + 4);
      if (delta & kCblkCnt)
      {
        if (!big)
          return S_FALSE;
        c.NumBlocks = delta & ~kCblkCnt;
      }
      return S_OK;
    }
    c.PartialRef = (a & 0x8000) != 0;
    c.Offset = GetUi16(p + 2);
    c.Block = GetUi32(p + 4);
    return c.Offset < ((UInt32)1 << clusterBits) ? S_OK : S_FALSE;
  }

  // compact: packs of 2 entries in 8 bytes, or 16 in 32, each ending with
  // the block number that the entries' own are counted from
  const UInt64 base = header + 8;
  const UInt64 total = (inode.Size + BlockSize() - 1) >> _blockBits;
  if (index >= total || clusterBits > 14)
    return S_FALSE;
  const UInt64 initial4 = ((32 - base % 32) / 4) & 7;    // up to a 32-byte boundary
  UInt64 num2 = 0;
  if ((advise & kAdvise_Compacted2B) && initial4 < total)
    num2 = (total - initial4) & ~(UInt64)15;
  UInt64 pos = base;
  unsigned shift = 2;
  if (index >= initial4)
  {
    pos += initial4 * 4;
    index -= initial4;
    if (index < num2)
      shift = 1;
    else
    {
      pos += num2 * 2;
      index -= num2;
    }
  }
  pos += index << shift;
  if (shift == 1 && clusterBits > 12)
    return k_Hr_Unsupported;
  const unsigned num = shift == 2 ? 2 : 16;
  const unsigned packSize = num << shift;
  const unsigned inPack = (unsigned)pos & (packSize - 1);
  Byte pack[32];
  RINOK(ReadMeta(inode.InMetabox(), pos - inPack, pack, packSize))
  c.NextPack = pos - inPack + packSize;
  const unsigned lowBits = MyMax(clusterBits, 12u);
  const unsigned bits = (packSize - 4) * 8 / num;
  int i = (int)(inPack >> shift);

  UInt32 low = PackedBits(pack, bits * (unsigned)i, lowBits, c.Type);
  if (c.Type == kType_NonHead)
  {
    if (low & kCblkCnt)
    {
      if (!big)
        return S_FALSE;
      c.NumBlocks = low & ~kCblkCnt;
    }
    return S_OK;
  }
  c.Offset = low;
  // the blocks of the extents that start before it in the pack
  UInt64 blocks = big ? 0 : 1;
  while (i > 0)
  {
    UInt32 type;
    i--;
    low = PackedBits(pack, bits * (unsigned)i, lowBits, type);
    if (type != kType_NonHead)
      blocks++;
    else if (!big)
    {
      i -= (int)low;
      if (i >= 0)
        blocks++;
    }
    else if (low & kCblkCnt)
    {
      i--;
      blocks += low & ~kCblkCnt;
    }
    else
    {
      if (low <= 1)
        return S_FALSE;
      i -= (int)low - 2;
    }
  }
  c.Block = GetUi32(pack + packSize - 4) + blocks;
  return c.Offset < ((UInt32)1 << clusterBits) ? S_OK : S_FALSE;
}

HRESULT CHandler::AddExtents(const CInode &inode, UInt32 advise, unsigned clusterBits, UInt64 numExtents, CItem &item)
{
  const unsigned recSize = 4u << ((advise >> 1) & 3);
  UInt64 pos = ((inode.End + 7) & ~(UInt64)7) + 8;
  pos = (pos + recSize - 1) & ~(UInt64)(recSize - 1);
  const bool metabox = inode.InMetabox();
  Byte p[32], next[32];
  UInt64 pa = 0;
  if (recSize == 4)
  {
    // one after another from here
    RINOK(ReadMeta(metabox, pos, p, 8))
    pa = GetUi64(p);
    pos += 8;
  }
  if (recSize >= 16)
  {
    if (numExtents == 0)
    {
      AddHole(item, inode.Size);
      return S_OK;
    }
    RINOK(ReadMeta(metabox, pos, p, recSize))
    if (GetUi32(p + 12) != 0 || (recSize > 16 && GetUi32(p + 16) != 0))
      return S_FALSE;
  }
  UInt64 la = 0;
  for (UInt64 i = 0; la < inode.Size; i++, pos += recSize)
  {
    UInt64 end;
    if (recSize < 16)
    {
      RINOK(ReadMeta(metabox, pos, p, recSize))
      end = la + ((UInt64)1 << clusterBits);
      if (recSize == 8)
        pa = GetUi32(p + 4);
    }
    else
    {
      // (p) already holds this one: read where the next starts
      pa = GetUi64(p + 4);
      end = inode.Size;
      if (i + 1 < numExtents)
      {
        RINOK(ReadMeta(metabox, pos + recSize, next, recSize))
        end = GetUi32(next + 12);
        if (recSize > 16)
          end |= (UInt64)GetUi32(next + 16) << 32;
        if (end <= la || end > inode.Size)
          return S_FALSE;
      }
    }
    end = MyMin(end, inode.Size);
    const UInt32 plen = GetUi32(p);
    const UInt32 packSize = plen & (2 * kMaxClusterSize - 1);
    const unsigned format = plen >> 28;
    if (end == inode.Size && (advise & kAdvise_Fragment))
      item.AddPiece(plen | (recSize > 4 ? pa << 32 : 0), end - la, end - la, kMethod_Stored, 0, kStream_Packed);
    else if (packSize == 0)
      AddHole(item, end - la);
    else if (format != 0)
    {
      if (!AddCluster(item, la, end - la, pa, packSize, format - 1, (plen & ((UInt32)1 << 27)) != 0, kStream_Image))
        return S_FALSE;
    }
    else if ((advise & kAdvise_Interlaced) && ((pa | packSize) & (BlockSize() - 1)) == 0)
    {
      if (!AddCluster(item, la, end - la, pa, packSize, kAlg_Interlaced, false, kStream_Image))
        return S_FALSE;
    }
    else if (end - la > packSize || !AddStored(item, pa, end - la, 0))
      return S_FALSE;
    if (recSize == 4)
      pa += packSize;
    la = end;
    if (recSize >= 16 && la < inode.Size)
      memcpy(p, next, recSize);
  }
  return S_OK;
}

HRESULT CHandler::AddCompressed(const CInode &inode, CItem &item)
{
  if (inode.Size == 0)
    return S_OK;
  Byte h[8];
  RINOK(ReadMeta(inode.InMetabox(), (inode.End + 7) & ~(UInt64)7, h, 8))
  if (h[7] & 0x80)
  {
    // the whole file is in the packed inode
    item.AddPiece(GetUi64(h) & ~((UInt64)1 << 63), inode.Size, inode.Size, kMethod_Stored, 0, kStream_Packed);
    return S_OK;
  }
  const UInt32 advise = GetUi16(h + 4);
  const unsigned clusterBits = _blockBits + (h[7] & 15);
  if (inode.Layout == kLayout_CompressedFull && (advise & kAdvise_Extents))
  {
    const UInt64 num = GetUi32(h) | ((UInt64)GetUi16(h + 6) << 32);
    return AddExtents(inode, advise, clusterBits, num, item);
  }
  const unsigned algs[2] = { h[6] & 15u, (unsigned)h[6] >> 4 };
  const bool fragment = (advise & kAdvise_Fragment) != 0;
  const UInt32 inlineSize = !fragment && (advise & kAdvise_InlineTail) ? GetUi16(h + 2) : 0;
  const bool big1 = (advise & kAdvise_BigCluster1) != 0;
  const bool big2 = (advise & kAdvise_BigCluster2) != 0;
  if (inode.Layout == kLayout_CompressedCompact && big1 != big2)
    return S_FALSE;

  const UInt64 num = ((inode.Size - 1) >> clusterBits) + 1;
  CCluster head, next;
  RINOK(ReadCluster(inode, 0, clusterBits, advise, head))
  if (head.Type == kType_NonHead || head.Offset != 0)
    return S_FALSE;
  UInt64 la = 0;
  UInt64 i = 0;
  UInt64 lastPack = head.NextPack;
  while (la < inode.Size)
  {
    // from this head to the next one
    UInt32 numBlocks = 0;
    UInt64 end = inode.Size;
    const UInt64 first = i + 1;
    next = head;
    for (i = first; i < num; i++)
    {
      RINOK(ReadCluster(inode, i, clusterBits, advise, next))
      lastPack = next.NextPack;
      if (i == first && next.Type == kType_NonHead)
        numBlocks = next.NumBlocks;
      if (next.Type != kType_NonHead)
      {
        end = MyMin((i << clusterBits) + next.Offset, inode.Size);
        break;
      }
    }
    const bool last = end == inode.Size;
    // the last cluster's index tells where inline data is, even when the
    // extent it starts is past the end
    const UInt64 size = end - la;
    if (last && fragment)
    {
      UInt64 offset = GetUi32(h);
      if (inode.Layout == kLayout_CompressedFull)
        offset |= head.Block << 32;
      item.AddPiece(offset, size, size, kMethod_Stored, 0, kStream_Packed);
      return S_OK;
    }
    UInt64 pos = head.Block << _blockBits;
    UInt64 packSize;
    UInt32 stream = kStream_Image;
    if (last && inlineSize != 0)
    {
      pos = lastPack;
      packSize = inlineSize;
      if ((pos & (BlockSize() - 1)) + packSize > BlockSize())
        return S_FALSE;
      if (inode.InMetabox())
        stream = kStream_Metabox;
    }
    else
    {
      const bool big = head.Type == kType_Head1 ? big1 : big2;
      if (!big || (first << clusterBits) >= inode.Size || (first < num && i == first))
        numBlocks = 1;
      if (numBlocks == 0)
        return S_FALSE;
      packSize = (UInt64)numBlocks << _blockBits;
    }
    if (head.Type == kType_Plain)
    {
      if (size > packSize)
        return S_FALSE;
      // stored; interlaced, the start is at its own offset in the block and
      // the rest before it
      if ((advise & kAdvise_Interlaced) && (la & (BlockSize() - 1)) != 0)
      {
        if (!AddCluster(item, la, size, pos, packSize, kAlg_Interlaced, false, stream))
          return S_FALSE;
      }
      else if (stream == kStream_Metabox)
        item.AddPiece(pos, size, size, kMethod_Stored, 0, stream);
      else if (!AddStored(item, pos, size, 0))
        return S_FALSE;
    }
    else if (!AddCluster(item, la, size, pos, packSize, algs[head.Type == kType_Head2 ? 1 : 0],
        head.PartialRef, stream))
      return S_FALSE;
    la = end;
    head = next;
  }
  return S_OK;
}

HRESULT CHandler::AddPieces(const CInode &inode, CItem &item)
{
  item.Pieces.Clear();
  item.Size = item.PackSize = 0;
  HRESULT res;
  if (inode.IsCompressed())
    res = AddCompressed(inode, item);
  else if (inode.Layout == kLayout_Chunks)
    res = AddChunks(inode, item);
  else
    res = AddFlat(inode, item);
  if (res == S_OK && item.Size != inode.Size)
    res = S_FALSE;
  return res;
}

HRESULT CHandler::LoadPieces(unsigned index)
{
  CItem &item = _items[index];
  const CInode &inode = _inodes[(size_t)item.Aux];
  if (item.Size == 0 || !item.Pieces.IsEmpty() || !inode.HasData())
    return S_OK;
  const UInt64 packSize = item.PackSize;
  const HRESULT res = AddPieces(inode, item);
  item.Size = inode.Size;
  item.PackSize = packSize;
  if (res != S_OK)
    item.Pieces.Clear();
  return res;
}

// ---------- compression ----------

static HRESULT Inflate(const Byte *src, size_t srcSize, Byte *dest, size_t destSize, bool partial)
{
  z_stream z;
  memset(&z, 0, sizeof(z));
  if (inflateInit2(&z, -15) != Z_OK)
    return E_OUTOFMEMORY;
  z.next_in = (Bytef *)src;
  z.avail_in = (uInt)srcSize;
  z.next_out = dest;
  z.avail_out = (uInt)destSize;
  const int r = inflate(&z, partial ? Z_SYNC_FLUSH : Z_FINISH);
  const bool full = z.avail_out == 0;
  inflateEnd(&z);
  return full && (r == Z_STREAM_END || (partial && (r == Z_OK || r == Z_BUF_ERROR))) ? S_OK : k_Hr_DataError;
}

static HRESULT Unzstd(const Byte *src, size_t srcSize, Byte *dest, size_t destSize, bool partial)
{
  ZSTD_DStream *z = ZSTD_createDStream();
  if (!z)
    return E_OUTOFMEMORY;
  ZSTD_inBuffer in = { src, srcSize, 0 };
  ZSTD_outBuffer out = { dest, destSize, 0 };
  size_t r;
  for (;;)
  {
    const size_t inPos = in.pos, outPos = out.pos;
    r = ZSTD_decompressStream(z, &out, &in);
    if (ZSTD_isError(r) || r == 0 || (in.pos == inPos && out.pos == outPos))
      break;
  }
  ZSTD_freeDStream(z);
  return out.pos == destSize && (r == 0 || (partial && !ZSTD_isError(r))) ? S_OK : k_Hr_DataError;
}

HRESULT CHandler::DecodePiece(const CItem &, const CPiece &piece, CByteBuffer &packed, Byte *dest)
{
  const unsigned alg = (unsigned)piece.Aux & 0xFF;
  const bool partial = (piece.Aux & kAux_Partial) != 0;
  const size_t size = (size_t)piece.Size;
  if (alg == kAlg_Interlaced)
  {
    const size_t offset = (size_t)(piece.Aux >> kAux_OffsetShift);
    const size_t head = MyMin((size_t)BlockSize() - offset, size);
    if (packed.Size() < BlockSize() || size - head > packed.Size())
      return k_Hr_DataError;
    memcpy(dest, (const Byte *)packed + packed.Size() - BlockSize() + offset, head);
    memcpy(dest + head, packed, size - head);
    return S_OK;
  }
  // the data ends where its last block does, after zeros
  Byte *src = packed;
  size_t srcSize = packed.Size();
  while (srcSize != 0 && *src == 0)
  {
    src++;
    srcSize--;
  }
  if (srcSize == 0)
    return k_Hr_DataError;
  switch (alg)
  {
    case kAlg_Lz4:
    {
      // images made for the first kernels have the zeros at the end, so
      // where the data ends isn't known
      const int n = partial || !_zeroPadding ?
          LZ4_decompress_safe_partial((const char *)src, (char *)dest, (int)srcSize, (int)size, (int)size) :
          LZ4_decompress_safe((const char *)src, (char *)dest, (int)srcSize, (int)size);
      return n >= 0 && (size_t)n == size ? S_OK : k_Hr_DataError;
    }
    case kAlg_Lzma:
    {
      // MicroLZMA: the first byte, always 0 in LZMA, is the properties inverted
      const UInt64 aux = (Byte)~*src | ((UInt64)(8 << 20) << 8);
      *src = 0;
      return DecodeMethod(kMethod_LzmaRaw, aux, src, srcSize, dest, size);
    }
    case kAlg_Deflate: return Inflate(src, srcSize, dest, size, partial);
    case kAlg_Zstd: return Unzstd(src, srcSize, dest, size, partial);
    default: return k_Hr_Unsupported;
  }
}

// ---------- the tree ----------

static const char * const k_Methods[kAlg_NumMax] = { "LZ4", "LZMA", "Deflate", "ZSTD" };

void CHandler::SetMethod(const CInode &inode, CItem &item)
{
  if (!inode.IsCompressed())
  {
    item.Method = "Copy";
    return;
  }
  UInt32 algs = 0;
  if ((_algs & (_algs - 1)) == 0)
    algs = _algs;                 // the only one in the image
  else
  {
    Byte h[8];
    if (ReadMeta(inode.InMetabox(), (inode.End + 7) & ~(UInt64)7, h, 8) != S_OK || (h[7] & 0x80))
      return;
    if (inode.Layout == kLayout_CompressedFull && (GetUi16(h + 4) & kAdvise_Extents))
      return;
    algs = ((UInt32)1 << (h[6] & 15)) | ((UInt32)1 << (h[6] >> 4));
    // the second is for a few clusters, and LZ4 when it isn't used
    if ((h[6] >> 4) == 0 && (h[6] & 15) != 0)
      algs &= ~(UInt32)1;
  }
  for (unsigned i = 0; i < kAlg_NumMax; i++)
    if (algs & ((UInt32)1 << i))
    {
      item.Method.Add_Space_if_NotEmpty();
      item.Method += k_Methods[i];
    }
}

HRESULT CHandler::ReadLink(const CInode &inode, UString &target)
{
  if (inode.Size == 0 || inode.Size > BlockSize())
    return S_FALSE;
  CItem item;
  RINOK(AddPieces(inode, item))
  CMyComPtr<IInStream> s;
  RINOK(CreateOwnStream(&item, s))
  CByteBuffer buf((size_t)inode.Size);
  if (ReadAt(s, 0, buf, buf.Size()) != S_OK)
    return S_FALSE;
  target = NameField(buf, buf.Size(), true);
  return S_OK;
}

HRESULT CHandler::ReadDir(const CInode &dir, const UString &prefix, std::vector<unsigned> &dirs)
{
  CItem dirItem;
  RINOK(AddPieces(dir, dirItem))
  CMyComPtr<IInStream> s;
  RINOK(CreateOwnStream(&dirItem, s))
  CByteBuffer block(BlockSize());
  bool damaged = false;
  for (UInt64 pos = 0; pos < dir.Size; pos += BlockSize())
  {
    const UInt32 size = (UInt32)MyMin((UInt64)BlockSize(), dir.Size - pos);
    const HRESULT r = ReadAt(s, pos, block, size);
    if (r != S_OK)
      return S_FALSE;
    const Byte *p = block;
    const UInt32 namesStart = size >= 12 ? GetUi16(p + 8) : 0;
    if (namesStart < 12 || namesStart % 12 != 0 || namesStart > size)
      return S_FALSE;
    const UInt32 num = namesStart / 12;
    for (UInt32 i = 0; i < num; i++)
    {
      const Byte *e = p + i * 12;
      const UInt32 start = GetUi16(e + 8);
      UInt32 end = i + 1 < num ? GetUi16(e + 12 + 8) : size;
      if (start < namesStart || start > end || end > size)
        return S_FALSE;
      if (i + 1 == num)
      {
        const void *z = memchr(p + start, 0, end - start);
        if (z)
          end = (UInt32)((const Byte *)z - p);
      }
      const UInt32 len = end - start;
      if (len == 0 || len > 255)
        return S_FALSE;
      if (p[start] == '.' && (len == 1 || (len == 2 && p[start + 1] == '.')))
        continue;
      CInode inode;
      const HRESULT res = ReadInode(GetUi64(e), inode);
      if (res != S_OK)
      {
        if (res != S_FALSE)
          return res;
        damaged = true;
        continue;
      }
      CItem item;
      item.Path = prefix;
      item.Path += NameField(p + start, len, false);
      if (item.Path.Len() > kMaxPathLen)
        return S_FALSE;
      item.IsDir = inode.IsDir();
      item.PosixAttrib = inode.Mode;
      item.SetMTime_Unix(inode.MTime);
      const UInt64 ft = (((UInt64)item.MTime.dwHighDateTime << 32) | item.MTime.dwLowDateTime)
          + (inode.MTimeNs < 1000000000 ? inode.MTimeNs / 100 : 0);
      item.MTime.dwLowDateTime = (DWORD)ft;
      item.MTime.dwHighDateTime = (DWORD)(ft >> 32);
      item.Aux = _inodes.size();
      if (!item.IsDir && inode.HasData())
      {
        item.Size = item.PackSize = inode.Size;
        if (inode.IsCompressed())
          item.PackSize = (inode.StartBlock & (_incompat & kIncompat_48Bit ? ~(UInt64)0 : 0xFFFFFFFF)) << _blockBits;
        SetMethod(inode, item);
        if (inode.IsLink() && ReadLink(inode, item.SymLink) != S_OK)
          damaged = true;
      }
      if (item.IsDir)
        dirs.push_back(_items.Size());
      _inodes.push_back(inode);
      _items.Add(item);
    }
  }
  return damaged ? S_FALSE : S_OK;
}

static UInt32 Crc32c(UInt32 crc, const Byte *p, size_t size)
{
  for (; size != 0; size--)
  {
    crc ^= *p++;
    for (unsigned k = 0; k < 8; k++)
      crc = (crc >> 1) ^ (0x82F63B78 & ((UInt32)0 - (crc & 1)));
  }
  return crc;
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *callback)
{
  RINOK(GetStreamSize(stream, _fileSize))
  Byte sb[256];
  memset(sb, 0, sizeof(sb));
  if (_fileSize < kSuperOffset + kSuperSize)
    return S_FALSE;
  RINOK(ReadAt(stream, kSuperOffset, sb, kSuperSize))
  if (memcmp(sb, k_Signature, sizeof(k_Signature)) != 0)
    return S_FALSE;
  _blockBits = sb[12];
  if (_blockBits < 9 || _blockBits > 16)
    return S_FALSE;
  const UInt32 sbSize = kSuperSize + (UInt32)sb[13] * 16;
  if (sbSize > kSuperSize)
    RINOK(ReadAt(stream, kSuperOffset + kSuperSize, sb + kSuperSize,
        MyMin(sbSize, (UInt32)sizeof(sb)) - kSuperSize))
  _incompat = GetUi32(sb + 80);
  if ((_incompat & ~(UInt32)kIncompat_All) != 0)
    return S_FALSE;

  _stream = stream;       // for the streams made below
  _cache.Alloc((size_t)kNumLines << kLineBits);
  _cacheTags.assign(kNumLines, 0);
  _cacheSizes.assign(kNumLines, 0);

  const UInt32 compat = GetUi32(sb + 8);
  _epoch = (Int64)GetUi64(sb + 24);
  _fixedNs = GetUi32(sb + 32);
  UInt64 blocks = GetUi32(sb + 36);
  _metaStart = (UInt64)GetUi32(sb + 40) << _blockBits;
  UInt64 rootNid = GetUi16(sb + 14);
  if ((_incompat & kIncompat_48Bit) && GetUi64(sb + 112) != 0)
  {
    blocks |= rootNid << 32;
    rootNid = GetUi64(sb + 112);
  }
  _zeroPadding = (_incompat & kIncompat_Lz4ZeroPadding) != 0;
  _algs = (_incompat & kIncompat_ComprCfgs) ? GetUi16(sb + 84) : 1;
  if (_algs == 0)
    _algs = 1;

  if (compat & kCompat_SbChecksum)
  {
    // of the rest of the superblock's block, with this field as 0
    const UInt32 size = BlockSize() > kSuperOffset ? BlockSize() - kSuperOffset : BlockSize();
    CByteBuffer buf(size);
    HRESULT r = ReadAt(stream, kSuperOffset, buf, size);
    if (r == S_OK)
    {
      memset((Byte *)buf + 4, 0, 4);
      if (Crc32c(0xFFFFFFFF, buf, size) != GetUi32(sb + 4))
        r = S_FALSE;
    }
    if (r != S_OK)
      _errorFlags |= kpv_ErrorFlags_HeadersError;
  }

  if (_incompat & kIncompat_DeviceTable)
  {
    const UInt32 num = GetUi16(sb + 86);
    UInt64 pos = (UInt64)GetUi16(sb + 88) * 128;
    for (UInt32 i = 0; i < num; i++, pos += 128)
    {
      Byte d[80];
      if (ReadMeta(false, pos, d, sizeof(d)) != S_OK)
        return S_FALSE;
      const bool is48 = (_incompat & kIncompat_48Bit) != 0;
      CDevice dev;
      dev.Size = (GetUi32(d + 64) | (is48 ? (UInt64)GetUi16(d + 72) << 32 : 0)) << _blockBits;
      dev.Start = (GetUi32(d + 68) | (is48 ? (UInt64)GetUi16(d + 74) << 32 : 0)) << _blockBits;
      _devices.push_back(dev);
    }
  }

  _extraStreams.AddNew();
  _extraStreams.AddNew();
  if (_incompat & kIncompat_Metabox)
  {
    const UInt64 nid = sbSize >= 136 ? GetUi64(sb + 128) : 0;
    CInode inode;
    if (nid == 0 || (nid & kNidMetabox) || ReadInode(nid, inode) != S_OK
        || AddPieces(inode, _metaItem) != S_OK)
      return S_FALSE;
    FOR_VECTOR (i, _metaItem.Pieces)
      if (_metaItem.Pieces[i].Stream != kStream_Image)
        return S_FALSE;
    RINOK(CreateOwnStream(&_metaItem, _extraStreams[kStream_Metabox - 1]))
  }
  if (_incompat & kIncompat_Fragments)
  {
    // the bit also stands for deduplication: there may be none
    const UInt64 nid = GetUi64(sb + 96);
    if (nid != 0)
    {
      CInode inode;
      bool ok = (nid & kNidMetabox) == 0 && ReadInode(nid, inode) == S_OK
          && AddPieces(inode, _packedItem) == S_OK;
      if (ok)
        FOR_VECTOR (i, _packedItem.Pieces)
          if (_packedItem.Pieces[i].Stream == kStream_Packed)
            ok = false;
      if (ok)
      {
        RINOK(CreateOwnStream(&_packedItem, _extraStreams[kStream_Packed - 1]))
      }
      else
        _errorFlags |= kpv_ErrorFlags_HeadersError;
    }
  }

  CInode root;
  {
    const HRESULT r = ReadInode(rootNid, root);
    if (r != S_OK)
      return r;
    if (!root.IsDir())
      return S_FALSE;
  }
  std::unordered_set<UInt64> seen;
  seen.insert(root.Nid);
  // directories in a sound image don't share blocks: this ends broken ones
  UInt64 dirBytes = MyMax(_fileSize, (UInt64)1 << 26);
  std::vector<unsigned> dirs;
  UInt64 numDone = 0;
  {
    const HRESULT r = root.Size > dirBytes ? S_FALSE : ReadDir(root, UString(), dirs);
    if (r != S_OK && r != S_FALSE && r != k_Hr_Unsupported)
      return r;
    if (r != S_OK)
    {
      if (_items.IsEmpty())
        return S_FALSE;
      _errorFlags |= kpv_ErrorFlags_HeadersError;
    }
  }
  for (size_t i = 0; i < dirs.size(); i++)
  {
    if (callback && _items.Size() - numDone > 1000)
    {
      numDone = _items.Size();
      RINOK(callback->SetCompleted(&numDone, NULL))
    }
    const CInode dir = _inodes[(size_t)_items[dirs[i]].Aux];
    HRESULT r = S_FALSE;
    if (seen.insert(dir.Nid).second && dir.Size <= dirBytes)
    {
      dirBytes -= dir.Size;
      UString prefix = _items[dirs[i]].Path;
      prefix += L'/';
      r = ReadDir(dir, prefix, dirs);
    }
    if (r == S_FALSE || r == k_Hr_Unsupported)
      _errorFlags |= kpv_ErrorFlags_HeadersError;
    else if (r != S_OK)
      return r;
  }

  _phySize = blocks << _blockBits;
  if (_phySize > _fileSize)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    _phySize = _fileSize;
  }
  else if (_fileSize - _phySize >= 64)
  {
    // Android's verified boot adds its hash tree and a footer
    Byte footer[4];
    RINOK(ReadAt(stream, _fileSize - 64, footer, sizeof(footer)))
    if (memcmp(footer, "AVBf", 4) == 0)
      _phySize = _fileSize;
  }
  _comment = NameField(sb + 64, 16, true);
  return S_OK;
}

// ---------- properties ----------

static const Byte kProps[] =
{
  kpidPath,
  kpidIsDir,
  kpidSize,
  kpidPackSize,
  kpidMTime,
  kpidPosixAttrib,
  kpidMethod,
  kpidINode,
  kpidLinks,
  kpidSymLink,
  kpidUserId,
  kpidGroupId
};

void CHandler::GetPropList(const Byte *&props, UInt32 &num) const
{
  props = kProps;
  num = Z7_ARRAY_SIZE(kProps);
}

void CHandler::GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop)
{
  const CInode &inode = _inodes[(size_t)item.Aux];
  switch (propID)
  {
    case kpidINode: prop = inode.Nid; break;
    case kpidLinks: prop = inode.NumLinks; break;
    case kpidUserId: prop = inode.Uid; break;
    case kpidGroupId: prop = inode.Gid; break;
    default: break;
  }
}

API_FUNC_static_IsArc IsArc_Erofs(const Byte *p, size_t size)
{
  if (size < kSuperOffset + kSuperSize)
    return k_IsArc_Res_NEED_MORE;
  p += kSuperOffset;
  return memcmp(p, k_Signature, sizeof(k_Signature)) == 0
      && p[12] >= 9 && p[12] <= 16
      && (GetUi32(p + 80) & ~(UInt32)kIncompat_All) == 0 ?
      k_IsArc_Res_YES : k_IsArc_Res_NO;
}
}

REGISTER_ARC_I(
  "EROFS", "erofs img", NULL, 0xBD,
  k_Signature,
  kSuperOffset,
  0,
  IsArc_Erofs)

}}
