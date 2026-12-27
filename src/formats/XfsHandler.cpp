// XfsHandler.cpp -- 7zfm-qt: XFS volumes, read only, from a device or an
// image of it. Written from "XFS Algorithms & Data Structures", the format's
// documentation, and after Haiku's driver (MIT license, see
// LICENSE.haiku-xfs), and checked against volumes made by Linux.
//
// Versions 4 and 5 are read, with all that mkfs.xfs can turn on. XFS keeps
// checksums of its metadata only (version 5): they are checked, but damaged
// data goes unnoticed. Files on a separate realtime device are "unavailable
// data". The log isn't replayed: a volume that wasn't unmounted may lack its
// last changes, and there is a warning (IsLogClean).
//
// The map of a file's extents is read when the file is (LoadPieces).

#include "Common/ComTry.h"
#include "Common/IntToString.h"
#include "Common/MyBuffer.h"

#include "Windows/PropVariantUtils.h"
#include "Windows/TimeUtils.h"

#include "7zip/Common/RegisterArc.h"
#include "7zip/Common/StreamUtils.h"

#include "common/Crc32c.h"
#include "common/ItemArchive.h"

#include <string.h>
#include <unordered_set>
#include <vector>

using namespace NWindows;

namespace NArchive {
namespace NXfs {

using namespace NItemArc;

static const Byte k_Signature[] = { 'X', 'F', 'S', 'B' };
static const unsigned kSuperSize = 512;

enum
{
  kVersion_MoreBits = 0x8000,
  kVersion_DirV2 = 0x2000,

  kFeatures2_FType = 0x200,

  kIncompat_FType = 1 << 0,
  kIncompat_NeedsRepair = 1 << 4,
  kIncompat_Zoned = 1 << 9,
  kIncompat_ZoneGaps = 1 << 10,
  kIncompat_Known = (1 << 11) - 1
};

enum
{
  kFormat_Dev,
  kFormat_Local,
  kFormat_Extents,
  kFormat_BTree
};

static const UInt32 kFlag_Realtime = 1;
static const UInt64 kFlag2_BigTime = 1 << 3;
static const UInt64 kFlag2_ManyExtents = 1 << 4;

static const UInt32 kMagic_Inode = 0x494E;            // "IN"
static const UInt32 kMagic_ExtentTree4 = 0x424D4150;  // "BMAP"
static const UInt32 kMagic_ExtentTree5 = 0x424D4133;  // "BMA3"
static const UInt32 kMagic_DirBlock4 = 0x58443242;    // "XD2B": the only one
static const UInt32 kMagic_DirBlock5 = 0x58444233;    // "XDB3"
static const UInt32 kMagic_DirData4 = 0x58443244;     // "XD2D"
static const UInt32 kMagic_DirData5 = 0x58444433;     // "XDD3"
static const UInt32 kMagic_Symlink = 0x58534C4D;      // "XSLM"
static const UInt32 kMagic_LogRecord = 0xFEEDBABE;

// where a folder's hash index starts; its entries are before
static const UInt64 kDirIndexOffset = (UInt64)1 << 35;
static const unsigned kMaxLevel = 9;
static const unsigned kMaxLink = 1024;
static const UInt64 kMaxFileSize = (UInt64)1 << 62;
static const unsigned kMaxPathLen = 1 << 13;
static const unsigned kLogSector = 512;

// CPiece::Stream: no stream for the realtime device
enum { kStream_Image, kStream_OtherDevice };

static const UInt32 S_IFMT_ = 0xF000, S_IFDIR_ = 0x4000, S_IFREG_ = 0x8000, S_IFLNK_ = 0xA000;

static UInt32 GetBe16_(const Byte *p) { return ((UInt32)p[0] << 8) | p[1]; }
static UInt64 GetBe64_(const Byte *p) { return ((UInt64)GetBe32(p) << 32) | GetBe32(p + 4); }

struct CTime
{
  Int64 Sec;
  UInt32 Ns;

  void Parse(const Byte *p, bool big)
  {
    if (big)
    {
      // nanoseconds from the first time that 32 bits of seconds can tell
      const UInt64 v = GetBe64_(p);
      Sec = (Int64)(v / 1000000000) - ((Int64)1 << 31);
      Ns = (UInt32)(v % 1000000000);
    }
    else
    {
      Sec = (Int32)GetBe32(p);
      Ns = GetBe32(p + 4);
    }
  }
  void ToFileTime(FILETIME &ft) const
  {
    NTime::UnixTime64_To_FileTime(Sec, ft);
    const UInt64 v = (((UInt64)ft.dwHighDateTime << 32) | ft.dwLowDateTime) + (Ns < 1000000000 ? Ns / 100 : 0);
    ft.dwLowDateTime = (DWORD)v;
    ft.dwHighDateTime = (DWORD)(v >> 32);
  }
};

struct CInode
{
  UInt64 Id;
  UInt64 Size;
  UInt64 NumBlocks;
  CTime ATime;
  CTime MTime;
  CTime CTime_;
  CTime CrTime;       // when it was made (version 5)
  UInt32 Mode;
  UInt32 Uid;
  UInt32 Gid;
  UInt32 NumLinks;
  bool HasCrTime;
  bool Damaged;       // its checksum is wrong

  CInode(): Damaged(false) {}
  bool IsDir() const { return (Mode & S_IFMT_) == S_IFDIR_; }
  bool IsLink() const { return (Mode & S_IFMT_) == S_IFLNK_; }
  bool HasData() const { return IsLink() || (Mode & S_IFMT_) == S_IFREG_; }
};

// an inode as it is on the volume
struct CRawInode
{
  CByteBuffer Data;
  Byte Format;
  bool Realtime;
  UInt64 NumExtents;
  const Byte *Fork;       // in Data: the content, or the map of it
  UInt32 ForkSize;
};

struct CExtent
{
  UInt64 Offset;          // in the file, in blocks
  UInt64 Block;
  UInt64 NumBlocks;
  bool Unwritten;         // allocated only: zeros
};

struct CDirEntry
{
  UInt64 Inode;
  AString Name;
};

class CHandler Z7_final: public CHandlerBase
{
  std::vector<CInode> _inodes;        // CItem::Aux is an index

  UInt64 _fileSize;
  UInt64 _numBlocks;
  UInt64 _rtStart;          // the realtime part of this device; 0: none
  UInt64 _rtBlocks;
  UInt64 _rtGroupBlocks;
  UInt32 _groupBlocks;
  UInt32 _numGroups;
  UInt32 _inodeSize;
  unsigned _blockBits;
  unsigned _inodeBits;            // log2(inodes in a block)
  unsigned _groupBlockBits;
  unsigned _rtGroupBits;
  unsigned _dirBlockBits;
  UInt32 _incompat;
  bool _v5;
  bool _hasFType;
  bool _damaged;

  // metadata is read in small steps: a direct-mapped cache
  enum { kLineBits = 15, kNumLines = 256 };
  CByteBuffer _cache;
  std::vector<UInt64> _cacheTags;     // line number + 1; 0: none
  std::vector<UInt32> _cacheSizes;

  UInt32 BlockSize() const { return (UInt32)1 << _blockBits; }

  HRESULT ReadMeta(UInt64 pos, void *data, size_t size);
  bool BlockToPos(UInt64 block, UInt64 numBlocks, UInt64 &pos) const;
  static bool CheckCrc(const Byte *p, size_t size, size_t crcOffset);
  HRESULT ReadInode(UInt64 id, CInode &inode, CRawInode &raw);
  HRESULT AddExtents(const Byte *p, UInt64 num, std::vector<CExtent> &extents) const;
  HRESULT ReadExtentTree(UInt64 id, UInt64 block, unsigned level, std::vector<CExtent> &extents);
  HRESULT ReadExtents(UInt64 id, const CRawInode &raw, std::vector<CExtent> &extents);
  HRESULT AddPieces(const CInode &inode, const CRawInode &raw, CItem &item);
  HRESULT ReadLink(const CInode &inode, const CRawInode &raw, CByteBuffer &link);
  bool ParseDirBlock(const Byte *p, UInt32 size, UInt64 id, UInt64 pos, std::vector<CDirEntry> &entries);
  HRESULT ReadDir(const CInode &inode, const CRawInode &raw, std::vector<CDirEntry> &entries);
  HRESULT IsLogClean(UInt64 pos, UInt64 size, bool &clean);
  bool ParseSuper(const Byte *sb);

  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
  void Close2() Z7_override
  {
    _inodes.clear();
    _cache.Free();
    _cacheTags.clear();
    _cacheSizes.clear();
    _damaged = false;
  }
  HRESULT LoadPieces(unsigned index) Z7_override;
  void GetPropList(const Byte *&props, UInt32 &num) const Z7_override;
  void GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop) Z7_override;
};

// ---------- metadata ----------

HRESULT CHandler::ReadMeta(UInt64 pos, void *data, size_t size)
{
  while (size != 0)
  {
    const UInt64 line = pos >> kLineBits;
    const unsigned slot = (unsigned)(line % kNumLines);
    Byte *p = (Byte *)_cache + ((size_t)slot << kLineBits);
    if (_cacheTags[slot] != line + 1)
    {
      _cacheTags[slot] = 0;
      if ((line << kLineBits) >= _fileSize)
        return S_FALSE;
      size_t got = (size_t)1 << kLineBits;
      // a disk's bad sector is damage like any other
      if (InStream_SeekSet(_stream, line << kLineBits) != S_OK || ReadStream(_stream, p, &got) != S_OK)
        return S_FALSE;
      _cacheSizes[slot] = (UInt32)got;
      _cacheTags[slot] = line + 1;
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

// a block number is the allocation group's, then the block's in it
bool CHandler::BlockToPos(UInt64 block, UInt64 numBlocks, UInt64 &pos) const
{
  const UInt64 group = block >> _groupBlockBits;
  const UInt64 inGroup = block & (((UInt64)1 << _groupBlockBits) - 1);
  if (group >= _numGroups || inGroup >= _groupBlocks || numBlocks > _groupBlocks - inGroup)
    return false;
  const UInt64 n = group * _groupBlocks + inGroup;
  if (n >= _numBlocks || numBlocks > _numBlocks - n)
    return false;
  pos = n << _blockBits;
  return true;
}

// the checksum counts its own field as zeros
bool CHandler::CheckCrc(const Byte *p, size_t size, size_t crcOffset)
{
  CByteBuffer buf(size);
  memcpy(buf, p, size);
  memset((Byte *)buf + crcOffset, 0, 4);
  return Crc32c(buf, size) == GetUi32(p + crcOffset);
}

HRESULT CHandler::ReadInode(UInt64 id, CInode &inode, CRawInode &raw)
{
  const UInt64 block = id >> _inodeBits;
  UInt64 pos;
  if (!BlockToPos(block, 1, pos))
    return S_FALSE;
  pos += (id & (((UInt64)1 << _inodeBits) - 1)) * _inodeSize;
  if (raw.Data.Size() != _inodeSize)
    raw.Data.Alloc(_inodeSize);
  RINOK(ReadMeta(pos, raw.Data, _inodeSize))
  const Byte *p = raw.Data;
  const unsigned version = p[4];
  if (GetBe16_(p) != kMagic_Inode || version == 0 || version > 3 || (version == 3) != _v5)
    return S_FALSE;
  inode.Id = id;
  inode.Mode = GetBe16_(p + 2);
  if (inode.Mode == 0)
    return S_FALSE;     // not in use
  inode.Damaged = _v5 && (!CheckCrc(p, _inodeSize, 100) || GetBe64_(p + 152) != id);
  inode.Uid = GetBe32(p + 8);
  inode.Gid = GetBe32(p + 12);
  inode.NumLinks = version == 1 ? GetBe16_(p + 6) : GetBe32(p + 16);
  inode.Size = GetBe64_(p + 56);
  inode.NumBlocks = GetBe64_(p + 64);
  if (inode.Size > kMaxFileSize)
    return S_FALSE;
  const UInt64 flags2 = _v5 ? GetBe64_(p + 120) : 0;
  const bool bigTime = (flags2 & kFlag2_BigTime) != 0;
  inode.ATime.Parse(p + 32, bigTime);
  inode.MTime.Parse(p + 40, bigTime);
  inode.CTime_.Parse(p + 48, bigTime);
  inode.HasCrTime = _v5;
  if (_v5)
    inode.CrTime.Parse(p + 144, bigTime);

  raw.Format = p[5];
  raw.Realtime = (GetBe16_(p + 90) & kFlag_Realtime) != 0 && (inode.Mode & S_IFMT_) == S_IFREG_;
  raw.NumExtents = (flags2 & kFlag2_ManyExtents) ? GetBe64_(p + 24) : GetBe32(p + 76);
  const UInt32 core = _v5 ? 176 : 100;
  raw.Fork = p + core;
  // the attributes follow
  raw.ForkSize = p[82] != 0 ? (UInt32)p[82] * 8 : _inodeSize - core;
  if (raw.ForkSize > _inodeSize - core)
    return S_FALSE;
  return S_OK;
}

// ---------- extents ----------

// They must go up, which also ends a tree that is broken into a loop.
HRESULT CHandler::AddExtents(const Byte *p, UInt64 num, std::vector<CExtent> &extents) const
{
  for (; num != 0; num--, p += 16)
  {
    const UInt64 a = GetBe64_(p), b = GetBe64_(p + 8);
    CExtent e;
    e.Unwritten = (a >> 63) != 0;
    e.Offset = (a & (((UInt64)1 << 63) - 1)) >> 9;
    e.Block = ((a & 0x1FF) << 43) | (b >> 21);
    e.NumBlocks = b & (((UInt32)1 << 21) - 1);
    if (e.NumBlocks == 0
        || (!extents.empty() && e.Offset < extents.back().Offset + extents.back().NumBlocks))
      return k_Hr_DataError;
    extents.push_back(e);
  }
  return S_OK;
}

HRESULT CHandler::ReadExtentTree(UInt64 id, UInt64 block, unsigned level, std::vector<CExtent> &extents)
{
  UInt64 pos;
  if (!BlockToPos(block, 1, pos))
    return k_Hr_DataError;
  CByteBuffer buf(BlockSize());
  RINOK(ReadMeta(pos, buf, BlockSize()))
  const Byte *p = buf;
  const UInt32 headerSize = _v5 ? 72 : 24;
  if (GetBe32(p) != (_v5 ? kMagic_ExtentTree5 : kMagic_ExtentTree4) || GetBe16_(p + 4) != level)
    return k_Hr_DataError;
  if (_v5 && (!CheckCrc(p, BlockSize(), 64) || GetBe64_(p + 56) != id))
    return k_Hr_DataError;
  const UInt32 num = GetBe16_(p + 6);
  const UInt32 maxNum = (BlockSize() - headerSize) / 16;
  if (num == 0 || num > maxNum)
    return k_Hr_DataError;
  p += headerSize;
  if (level == 0)
    return AddExtents(p, num, extents);
  p += (size_t)maxNum * 8;    // the keys
  for (UInt32 i = 0; i < num; i++)
    RINOK(ReadExtentTree(id, GetBe64_(p + (size_t)i * 8), level - 1, extents))
  return S_OK;
}

HRESULT CHandler::ReadExtents(UInt64 id, const CRawInode &raw, std::vector<CExtent> &extents)
{
  extents.clear();
  const Byte *p = raw.Fork;
  if (raw.Format == kFormat_Extents)
  {
    if (raw.NumExtents > raw.ForkSize / 16)
      return k_Hr_DataError;
    return AddExtents(p, raw.NumExtents, extents);
  }
  if (raw.Format != kFormat_BTree || raw.ForkSize < 4)
    return k_Hr_DataError;
  const unsigned level = GetBe16_(p);
  const UInt32 num = GetBe16_(p + 2);
  const UInt32 maxNum = (raw.ForkSize - 4) / 16;
  if (level == 0 || level > kMaxLevel || num > maxNum)
    return k_Hr_DataError;
  p += 4 + (size_t)maxNum * 8;
  for (UInt32 i = 0; i < num; i++)
    RINOK(ReadExtentTree(id, GetBe64_(p + (size_t)i * 8), level - 1, extents))
  return S_OK;
}

HRESULT CHandler::AddPieces(const CInode &inode, const CRawInode &raw, CItem &item)
{
  item.Pieces.Clear();
  item.Size = item.PackSize = 0;
  std::vector<CExtent> extents;
  RINOK(ReadExtents(inode.Id, raw, extents))
  UInt64 pos = 0;
  for (const CExtent &e: extents)
  {
    if (e.Offset >= (inode.Size + BlockSize() - 1) >> _blockBits)
      break;          // allocated past the end
    const UInt64 start = e.Offset << _blockBits;
    if (start != pos)
      item.AddPiece(0, 0, start - pos, kMethod_Zero);
    const UInt64 n = MyMin(e.NumBlocks << _blockBits, inode.Size - start);
    pos = start + n;
    if (e.Unwritten)
    {
      item.AddPiece(0, 0, n, kMethod_Zero);
      continue;
    }
    UInt64 from = 0;
    UInt32 stream = kStream_Image;
    if (raw.Realtime)
    {
      // in its groups as in the allocation groups, or else counted through
      UInt64 block = e.Block;
      if (_rtGroupBits != 0 && (_incompat & kIncompat_ZoneGaps) == 0)
        block = (block >> _rtGroupBits) * _rtGroupBlocks + (block & (((UInt64)1 << _rtGroupBits) - 1));
      if (_rtStart == 0)
        stream = kStream_OtherDevice;
      else if (block >= _rtBlocks || e.NumBlocks > _rtBlocks - block)
        return k_Hr_DataError;
      else
        from = (_rtStart + block) << _blockBits;
    }
    else if (!BlockToPos(e.Block, e.NumBlocks, from))
      return k_Hr_DataError;
    if (!item.Pieces.IsEmpty())
    {
      CPiece &last = item.Pieces.Back();
      if (last.Method == kMethod_Stored && stream == kStream_Image
          && last.Stream == stream && last.Offset + last.Size == from)
      {
        last.Size += n;
        last.PackSize += n;
        continue;
      }
    }
    item.AddPiece(from, n, n, kMethod_Stored, 0, stream);
  }
  if (pos < inode.Size)
    item.AddPiece(0, 0, inode.Size - pos, kMethod_Zero);
  item.Size = inode.Size;
  return S_OK;
}

HRESULT CHandler::LoadPieces(unsigned index)
{
  CItem &item = _items[index];
  if (item.Size == 0 || !item.Pieces.IsEmpty())
    return S_OK;
  const UInt64 size = item.Size;
  const UInt64 packSize = item.PackSize;
  const CInode &known = _inodes[(size_t)item.Aux];
  CInode inode;
  CRawInode raw;
  HRESULT res = known.Damaged ? k_Hr_DataError : ReadInode(known.Id, inode, raw);
  if (res == S_OK)
  {
    if (known.IsLink())
    {
      res = ReadLink(inode, raw, item.Inline);
      if (res == S_OK)
        item.AddPiece(0, size, size, kMethod_Inline);
    }
    else
      res = AddPieces(inode, raw, item);
  }
  item.Size = size;
  item.PackSize = packSize;
  if (res != S_OK)
    item.Pieces.Clear();
  return res == S_FALSE ? k_Hr_DataError : res;
}

// ---------- links and folders ----------

HRESULT CHandler::ReadLink(const CInode &inode, const CRawInode &raw, CByteBuffer &link)
{
  if (inode.Size == 0 || inode.Size > kMaxLink)
    return S_FALSE;
  const UInt32 size = (UInt32)inode.Size;
  if (raw.Format == kFormat_Local)
  {
    if (size > raw.ForkSize)
      return S_FALSE;
    link.CopyFrom(raw.Fork, size);
    return S_OK;
  }
  std::vector<CExtent> extents;
  RINOK(ReadExtents(inode.Id, raw, extents))
  link.Alloc(size);
  UInt32 done = 0;
  for (const CExtent &e: extents)
  {
    UInt64 pos;
    if (done == size || e.NumBlocks > 16 || !BlockToPos(e.Block, e.NumBlocks, pos))
      break;
    CByteBuffer buf((size_t)e.NumBlocks << _blockBits);
    RINOK(ReadMeta(pos, buf, buf.Size()))
    const Byte *p = buf;
    UInt32 n = (UInt32)MyMin(buf.Size(), (size_t)(size - done));
    if (_v5)
    {
      const UInt32 kHeaderSize = 56;
      if (GetBe32(p) != kMagic_Symlink || GetBe32(p + 4) != done || !CheckCrc(p, buf.Size(), 12)
          || GetBe64_(p + 32) != inode.Id)
        return S_FALSE;
      n = GetBe32(p + 8);
      if (n == 0 || n > size - done || n > buf.Size() - kHeaderSize)
        return S_FALSE;
      p += kHeaderSize;
    }
    memcpy((Byte *)link + done, p, n);
    done += n;
  }
  return done == size ? S_OK : S_FALSE;
}

// (pos): the block's, on the volume. Entries before the damage are kept
bool CHandler::ParseDirBlock(const Byte *p, UInt32 size, UInt64 id, UInt64 pos, std::vector<CDirEntry> &entries)
{
  const UInt32 magic = GetBe32(p);
  const bool single = magic == (_v5 ? kMagic_DirBlock5 : kMagic_DirBlock4);
  if (!single && magic != (_v5 ? kMagic_DirData5 : kMagic_DirData4))
    return false;
  bool ok = true;
  if (_v5)
  {
    if (GetBe64_(p + 40) != id)
      return false;
    ok = CheckCrc(p, size, 4) && GetBe64_(p + 8) == pos / 512;
  }
  UInt32 end = size;
  if (single)
  {
    // a hash index is at the end
    const UInt32 num = GetBe32(p + size - 8);
    if (num > (size - 8) / 8)
      return false;
    end = size - 8 - num * 8;
  }
  for (UInt32 i = _v5 ? 64 : 16; i < end;)
  {
    const UInt32 rem = end - i;
    if (rem < 8)
      return false;
    if (GetBe16_(p + i) == 0xFFFF)
    {
      const UInt32 len = GetBe16_(p + i + 2);
      if (len == 0 || len % 8 != 0 || len > rem)
        return false;
      i += len;
      continue;
    }
    if (rem < 16)
      return false;
    const UInt32 nameLen = p[i + 8];
    const UInt32 len = (8 + 1 + nameLen + (_hasFType ? 1 : 0) + 2 + 7) & ~(UInt32)7;
    if (nameLen == 0 || len > rem || GetBe16_(p + i + len - 2) != i)
      return false;
    const char *name = (const char *)(p + i + 9);
    if (!(name[0] == '.' && (nameLen == 1 || (nameLen == 2 && name[1] == '.'))))
    {
      CDirEntry e;
      e.Inode = GetBe64_(p + i);
      e.Name.SetFrom_CalcLen(name, nameLen);
      entries.push_back(e);
    }
    i += len;
  }
  return ok;
}

// S_FALSE: damaged; (entries) has what was found
HRESULT CHandler::ReadDir(const CInode &inode, const CRawInode &raw, std::vector<CDirEntry> &entries)
{
  entries.clear();
  if (raw.Format == kFormat_Local)
  {
    const Byte *p = raw.Fork;
    const UInt32 size = (UInt32)MyMin((UInt64)raw.ForkSize, inode.Size);
    if (size < 6)
      return S_FALSE;
    const UInt32 idSize = p[1] != 0 ? 8 : 4;
    UInt32 pos = 2 + idSize;
    for (unsigned i = p[0]; i != 0; i--)
    {
      if (pos + 3 > size)
        return S_FALSE;
      const UInt32 nameLen = p[pos];
      const UInt32 idPos = pos + 3 + nameLen + (_hasFType ? 1 : 0);
      if (nameLen == 0 || idPos + idSize > size)
        return S_FALSE;
      CDirEntry e;
      e.Name.SetFrom_CalcLen((const char *)(p + pos + 3), nameLen);
      e.Inode = idSize == 8 ? GetBe64_(p + idPos) : GetBe32(p + idPos);
      entries.push_back(e);
      pos = idPos + idSize;
    }
    return S_OK;
  }

  std::vector<CExtent> extents;
  bool damaged = false;
  {
    const HRESULT res = ReadExtents(inode.Id, raw, extents);
    if (res != S_OK && res != k_Hr_DataError)
      return res;
    damaged = res != S_OK;
  }
  const UInt32 dirBlockSize = (UInt32)1 << _dirBlockBits;
  const UInt32 perDirBlock = dirBlockSize >> _blockBits;
  CByteBuffer buf(dirBlockSize);
  UInt64 firstPos = 0;
  UInt32 have = 0;          // blocks of the folder block that were read
  UInt64 next = 0;
  for (const CExtent &e: extents)
  {
    if (e.Offset >= kDirIndexOffset >> _blockBits)
      break;
    UInt64 pos;
    if (e.Unwritten || !BlockToPos(e.Block, e.NumBlocks, pos))
    {
      damaged = true;
      have = 0;
      continue;
    }
    if (e.Offset != next)
    {
      // whole folder blocks may be missing (freed), not parts of one
      damaged = damaged || have != 0 || e.Offset % perDirBlock != 0;
      have = 0;
    }
    next = e.Offset + e.NumBlocks;
    for (UInt64 i = 0; i < e.NumBlocks; i++)
    {
      if (have == 0 && (e.Offset + i) % perDirBlock != 0)
        continue;
      if (have == 0)
        firstPos = pos + (i << _blockBits);
      const HRESULT res = ReadMeta(pos + (i << _blockBits), (Byte *)buf + ((size_t)have << _blockBits), BlockSize());
      if (res != S_OK)
      {
        if (res != S_FALSE)
          return res;
        return S_FALSE;     // past the end of the image
      }
      if (++have == perDirBlock)
      {
        have = 0;
        if (!ParseDirBlock(buf, dirBlockSize, inode.Id, firstPos, entries))
          damaged = true;
      }
    }
  }
  return damaged || have != 0 ? S_FALSE : S_OK;
}

// ---------- the log ----------

// Whether the log ends with the record that unmounting writes. Each 512-byte
// sector starts with the number of the pass over the log that wrote it (a
// record's first one has its magic there, and the pass next); so the end is
// where that changes. If this can't tell, it's S_FALSE.
HRESULT CHandler::IsLogClean(UInt64 pos, UInt64 size, bool &clean)
{
  clean = false;
  const UInt64 num = size / kLogSector;
  if (num < 2)
    return S_FALSE;
  Byte p[kLogSector];
  const auto readPass = [&](UInt64 i, UInt32 &pass) -> HRESULT
  {
    RINOK(ReadMeta(pos + i * kLogSector, p, 8))
    pass = GetBe32(p);
    if (pass == kMagic_LogRecord)
      pass = GetBe32(p + 4);
    return S_OK;
  };
  UInt32 first, last;
  RINOK(readPass(0, first))
  RINOK(readPass(num - 1, last))
  UInt64 end = num;       // the first sector of the pass before
  if (first != last)
  {
    UInt64 lo = 0, hi = num - 1;
    while (hi - lo > 1)
    {
      const UInt64 mid = lo + (hi - lo) / 2;
      UInt32 pass;
      RINOK(readPass(mid, pass))
      if (pass == first)
        lo = mid;
      else
        hi = mid;
    }
    end = hi;
  }
  // the last record; the largest have 256 KB, and 8 more sectors
  for (UInt64 i = 1; i <= 512 + 8 && i <= num; i++)
  {
    const UInt64 start = (end + num - i) % num;
    RINOK(ReadMeta(pos + start * kLogSector, p, kLogSector))
    if (GetBe32(p) != kMagic_LogRecord)
      continue;
    const UInt32 numOps = GetBe32(p + 40);
    const UInt32 recordSize = GetBe32(p + 320);
    // one of more than 32 KB may have more header sectors
    const UInt32 headers = (GetBe32(p + 8) & 2) && recordSize > (1 << 15) ? (recordSize + (1 << 15) - 1) >> 15 : 1;
    if (numOps != 1)
      return S_OK;
    RINOK(ReadMeta(pos + (start + headers) % num * kLogSector, p, 16))
    clean = (p[9] & 0x20) != 0;
    return S_OK;
  }
  return S_FALSE;
}

// ---------- the volume ----------

bool CHandler::ParseSuper(const Byte *sb)
{
  if (memcmp(sb, k_Signature, sizeof(k_Signature)) != 0)
    return false;
  const UInt32 version = GetBe16_(sb + 100);
  _v5 = (version & 15) == 5;
  if (!_v5 && (version & 15) != 4)
    return false;
  _blockBits = sb[120];
  const unsigned inodeSizeBits = sb[122];
  _inodeBits = sb[123];
  _groupBlockBits = sb[124];
  _inodeSize = GetBe16_(sb + 104);
  _numBlocks = GetBe64_(sb + 8);
  _groupBlocks = GetBe32(sb + 84);
  _numGroups = GetBe32(sb + 88);
  if (_blockBits < 9 || _blockBits > 16 || GetBe32(sb + 4) != BlockSize()
      || inodeSizeBits < 8 || inodeSizeBits > 11 || _inodeSize != (UInt32)1 << inodeSizeBits
      || _inodeBits + inodeSizeBits != _blockBits
      || (_v5 && inodeSizeBits < 9)
      || _groupBlockBits > 31 || _groupBlocks == 0 || _groupBlocks > (UInt32)1 << _groupBlockBits
      || _numGroups == 0 || _numBlocks == 0 || _numBlocks > (kMaxFileSize >> _blockBits)
      || _numBlocks > (UInt64)_groupBlocks * _numGroups
      || sb[192] > 16 - _blockBits)
    return false;
  _dirBlockBits = _blockBits + sb[192];

  _incompat = _v5 ? GetBe32(sb + 216) : 0;
  _hasFType = _v5 ? (_incompat & kIncompat_FType) != 0 :
      (version & kVersion_MoreBits) != 0 && (GetBe32(sb + 200) & kFeatures2_FType) != 0;

  _rtStart = 0;
  _rtBlocks = GetBe64_(sb + 16);
  _rtGroupBits = 0;
  _rtGroupBlocks = 0;
  if (_incompat & kIncompat_Zoned)
    _rtStart = GetBe64_(sb + 288);
  if (_v5 && GetBe32(sb + 272) != 0)
  {
    _rtGroupBits = sb[280];
    _rtGroupBlocks = (UInt64)GetBe32(sb + 276) * GetBe32(sb + 80);
    if (_rtGroupBits > 32)
      return false;
  }
  if (_rtStart != 0 && (_rtStart > (kMaxFileSize >> _blockBits) || _rtBlocks > (kMaxFileSize >> _blockBits)))
    return false;
  return true;
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *callback)
{
  Close2();
  RINOK(GetStreamSize(stream, _fileSize))
  Byte sb[kSuperSize];
  if (_fileSize < kSuperSize)
    return S_FALSE;
  RINOK(ReadAt(stream, 0, sb, kSuperSize))
  if (!ParseSuper(sb))
    return S_FALSE;

  _stream = stream;       // for the reads below
  _cache.Alloc((size_t)kNumLines << kLineBits);
  _cacheTags.assign(kNumLines, 0);
  _cacheSizes.assign(kNumLines, 0);

  if (_v5)
  {
    // the checksum is of the sector
    const UInt32 sectorSize = GetBe16_(sb + 102);
    bool ok = sectorSize >= 512 && sectorSize <= (1 << 15) && (sectorSize & (sectorSize - 1)) == 0;
    if (ok)
    {
      CByteBuffer buf(sectorSize);
      const HRESULT res = ReadMeta(0, buf, sectorSize);
      if (res != S_OK && res != S_FALSE)
        return res;
      ok = res == S_OK && CheckCrc(buf, sectorSize, 224);
    }
    if (!ok)
      _damaged = true;
  }
  _comment = NameField(sb + 108, 12, true);
  UInt64 end = _numBlocks;
  if (_rtStart != 0)
    end = MyMax(end, _rtStart + _rtBlocks);
  _phySize = end << _blockBits;
  if (_phySize > _fileSize)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    _phySize = _fileSize;
  }

  if ((_incompat & ~(UInt32)kIncompat_Known) != 0 || (!_v5 && (GetBe16_(sb + 100) & kVersion_DirV2) == 0))
  {
    _error = "The volume uses XFS features that are not supported";
    if (_v5)
    {
      char s[16];
      ConvertUInt32ToHex(_incompat & ~(UInt32)kIncompat_Known, s);
      _error += ": 0x";
      _error += s;
    }
    return S_OK;
  }

  // the realtime device has no stream: "unavailable data"
  _extraStreams.AddNew();

  CRawInode raw;
  CInode root;
  {
    const HRESULT res = ReadInode(GetBe64_(sb + 56), root, raw);
    if (res != S_OK && res != S_FALSE)
      return res;
    if (res != S_OK || !root.IsDir())
    {
      _errorFlags |= kpv_ErrorFlags_HeadersError;
      return S_OK;
    }
  }

  struct CDir
  {
    UInt64 Id;
    int Item;       // -1: the root
  };
  std::vector<CDir> dirs;
  std::unordered_set<UInt64> seen;
  {
    CDir d;
    d.Id = root.Id;
    d.Item = -1;
    dirs.push_back(d);
    seen.insert(d.Id);
  }
  // folders in a sound volume don't share blocks: this ends broken ones
  UInt64 numLeft = MyMax(_fileSize, (UInt64)1 << 26) / 8;
  std::vector<CDirEntry> entries;
  UInt64 numReported = 0;
  for (size_t i = 0; i < dirs.size(); i++)
  {
    const CDir dir = dirs[i];
    CInode inode;
    {
      HRESULT res = ReadInode(dir.Id, inode, raw);
      entries.clear();
      if (res == S_OK)
        res = ReadDir(inode, raw, entries);
      if (res != S_OK)
      {
        if (res != S_FALSE)
          return res;
        _damaged = true;
      }
      if (inode.Damaged)
        _damaged = true;
    }
    if (entries.size() > numLeft)
    {
      _damaged = true;
      break;
    }
    numLeft -= entries.size();
    UString prefix;
    if (dir.Item >= 0)
    {
      prefix = _items[(unsigned)dir.Item].Path;
      prefix += L'/';
    }
    for (const CDirEntry &e: entries)
    {
      if (callback && _items.Size() - numReported >= 10000)
      {
        numReported = _items.Size();
        RINOK(callback->SetCompleted(&numReported, NULL))
      }
      {
        const HRESULT res = ReadInode(e.Inode, inode, raw);
        if (res != S_OK)
        {
          if (res != S_FALSE)
            return res;
          _damaged = true;
          continue;
        }
      }
      if (inode.Damaged)
        _damaged = true;
      CItem item;
      item.Path = prefix;
      item.Path += NameField((const Byte *)e.Name.Ptr(), e.Name.Len(), false);
      if (item.Path.Len() > kMaxPathLen)
      {
        _damaged = true;
        continue;
      }
      item.IsDir = inode.IsDir();
      item.PosixAttrib = inode.Mode;
      item.MTime_Defined = true;
      inode.MTime.ToFileTime(item.MTime);
      item.Aux = _inodes.size();
      if (inode.HasData())
      {
        item.Size = inode.Size;
        item.PackSize = inode.NumBlocks <= (kMaxFileSize >> _blockBits) ? inode.NumBlocks << _blockBits : 0;
        if (inode.IsLink())
        {
          CByteBuffer link;
          if (ReadLink(inode, raw, link) == S_OK)
            item.SymLink = NameField(link, link.Size(), true);
          else
            _damaged = true;
        }
      }
      if (item.IsDir)
      {
        if (!seen.insert(inode.Id).second)
        {
          _damaged = true;
          continue;
        }
        CDir d;
        d.Id = inode.Id;
        d.Item = (int)_items.Size();
        dirs.push_back(d);
      }
      _inodes.push_back(inode);
      _items.Add(item);
    }
  }

  if (_incompat & kIncompat_NeedsRepair)
    _warning = "The volume is marked as needing repair (xfs_repair)";
  // 0: the log is on another device
  const UInt64 logBlock = GetBe64_(sb + 48);
  UInt64 logPos;
  if (logBlock != 0 && BlockToPos(logBlock, GetBe32(sb + 96), logPos))
  {
    bool clean;
    const HRESULT res = IsLogClean(logPos, (UInt64)GetBe32(sb + 96) << _blockBits, clean);
    if (res == S_OK && !clean)
    {
      if (!_warning.IsEmpty())
        _warning.Add_LF();
      _warning += "The volume is in use or wasn't unmounted. The last changes may be missing";
    }
    else if (res != S_OK && res != S_FALSE)
      return res;
  }
  if (_damaged)
    _errorFlags |= kpv_ErrorFlags_HeadersError;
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
  kpidCTime,
  kpidATime,
  kpidPosixAttrib,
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

static void TimeToProp(const CTime &t, NCOM::CPropVariant &prop)
{
  FILETIME ft;
  t.ToFileTime(ft);
  prop = ft;
}

void CHandler::GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop)
{
  const CInode &inode = _inodes[(size_t)item.Aux];
  switch (propID)
  {
    case kpidCTime: if (inode.HasCrTime) TimeToProp(inode.CrTime, prop); break;
    case kpidATime: TimeToProp(inode.ATime, prop); break;
    case kpidChangeTime: TimeToProp(inode.CTime_, prop); break;
    case kpidINode: prop = inode.Id; break;
    case kpidLinks: prop = inode.NumLinks; break;
    case kpidUserId: prop = inode.Uid; break;
    case kpidGroupId: prop = inode.Gid; break;
    default: break;
  }
}

API_FUNC_static_IsArc IsArc_Xfs(const Byte *p, size_t size)
{
  if (size < kSuperSize)
    return k_IsArc_Res_NEED_MORE;
  const unsigned version = p[101] & 15;
  return memcmp(p, k_Signature, sizeof(k_Signature)) == 0
      && (version == 4 || version == 5)
      && p[120] >= 9 && p[120] <= 16
      && GetBe32(p + 4) == (UInt32)1 << p[120] ?
      k_IsArc_Res_YES : k_IsArc_Res_NO;
}
}

REGISTER_ARC_I(
  "XFS", "xfs img", NULL, 0x9C,
  k_Signature,
  0,
  0,
  IsArc_Xfs)

}}
