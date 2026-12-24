// DiscNintendo.cpp -- 7zfm-qt: containers of GameCube and Wii disc images
// (see DiscImage.h; Dolphin's CISO is in DiscContainers.cpp):
//
//   WIA, RVZ  Wiimms ISO Tools' and Dolphin's: compressed chunks, a Wii
//             disc's partitions without their encryption and hashes
//   GCZ       Dolphin's older one: zlib blocks
//   WBFS      Wii Backup File System: the used blocks of a disc; may go on
//             in .wbf1, .wbf2 ...
//
// After Dolphin's docs/WiaAndRvz.md and nod (Luke Street, used under its
// MIT license, see LICENSE.nod). A Wii disc comes out as it was: hashes made
// again and encrypted with the key the file itself holds.

#include "DiscImage.h"

#include "Common/MyBuffer2.h"

#include "7zip/Common/RegisterArc.h"
#include "7zip/Common/StreamUtils.h"

#include "../common/ItemArchive.h"

#include "C/Aes.h"
#include "C/Alloc.h"
#include "C/Lzma2Dec.h"
#include "C/LzmaDec.h"
#include "C/Sha1.h"

#include <bzlib.h>
#include <zlib.h>
#include <zstd.h>

#include <string.h>
#include <vector>

namespace NArchive {
namespace NDisc {

using NItemArc::ReadAt;

static const UInt32 kSectorSize = 0x8000;
static const UInt32 kSectorHashes = 0x400;
static const UInt32 kSectorData = 0x7C00;
static const unsigned kGroupSectors = 64;
static const UInt32 kGroupSize = kGroupSectors * kSectorSize;     // 2 MiB

static const UInt64 kMiniDvdSize = 1459978240;       // GameCube
static const UInt64 kSingleLayerSize = 4699979776;
static const UInt64 kDualLayerSize = 8511160320;

static UString IsoName(IArchiveOpenCallback *callback)
{
  const UString arc = GetArcName(callback);
  if (arc.IsEmpty())
    return UString();
  UString s = BaseName(arc);
  s += ".iso";
  return s;
}

static void Sha1(const Byte *p, size_t size, Byte *digest)
{
  CSha1 sha;
  Sha1_Init(&sha);
  Sha1_Update(&sha, p, size);
  Sha1_Final(&sha, digest);
}

static bool Sha1Is(const Byte *p, size_t size, const Byte *expected)
{
  Byte digest[SHA1_DIGEST_SIZE];
  Sha1(p, size, digest);
  return memcmp(digest, expected, SHA1_DIGEST_SIZE) == 0;
}

// ---------- WIA / RVZ ----------

namespace NWia {

enum { kNone, kPurge, kBzip2, kLzma, kLzma2, kZstd };

static const unsigned kHeadSize = 0x48;
static const unsigned kDiscSize = 0xDC;
static const unsigned kPartSize = 0x30;
static const UInt32 kMaxExceptions = 52 * 64;     // in compressed data
static const UInt32 kMaxChunk = 1 << 28;

// the padding of these discs: a lagged Fibonacci generator's output
class CJunk
{
  enum { kK = 521, kJ = 32, kSeed = 17 };
  UInt32 _b[kK];
  size_t _pos;            // in bytes

  void Forward()
  {
    for (unsigned i = 0; i < kJ; i++)
      _b[i] ^= _b[i + kK - kJ];
    for (unsigned i = kJ; i < kK; i++)
      _b[i] ^= _b[i - kJ];
  }
public:
  enum { kSeedSize = kSeed * 4 };

  void Init(const Byte *seed, size_t skip)
  {
    for (unsigned i = 0; i < kSeed; i++)
      _b[i] = GetBe32(seed + i * 4);
    for (unsigned i = kSeed; i < kK; i++)
      _b[i] = (_b[i - kSeed] << 23) ^ (_b[i - kSeed + 1] >> 9) ^ _b[i - 1];
    for (unsigned i = 0; i < 4; i++)
      Forward();
    _pos = 0;
    for (; skip >= kK * 4; skip -= kK * 4)
      Forward();
    _pos = skip;
  }

  void Fill(Byte *dest, size_t size)
  {
    for (; size != 0; size--)
    {
      if (_pos == kK * 4)
      {
        Forward();
        _pos = 0;
      }
      static const Byte k_Shifts[4] = { 24, 18, 8, 0 };   // 18, not 16
      *dest++ = (Byte)(_b[_pos / 4] >> k_Shifts[_pos % 4]);
      _pos++;
    }
  }
};

struct CPartData
{
  UInt32 First;         // disc sectors
  UInt32 Num;
  UInt32 Group;
  UInt32 NumGroups;

  bool Has(UInt32 sector) const { return sector >= First && sector - First < Num; }
};

struct CPart
{
  Byte Key[16];
  CPartData Data[2];
};

struct CRaw
{
  UInt64 Start;         // of its first sector
  UInt64 End;
  UInt32 Group;
  UInt32 NumGroups;
};

struct CGroup
{
  UInt32 Offset4;
  UInt32 Size;
  UInt32 Packed;        // RVZ: the size with the junk packed; 0: isn't
};

struct CException
{
  UInt32 Sector;        // in the chunk
  UInt32 Offset;        // in the sector's hashes
  Byte Hash[SHA1_DIGEST_SIZE];
};

class CHandler Z7_final: public CBlockHandler
{
  std::vector<CPart> _parts;
  std::vector<CRaw> _raws;
  std::vector<CGroup> _groups;
  Byte _discHead[0x80];
  Byte _props[7];
  unsigned _propsSize;
  unsigned _compression;
  UInt32 _chunkSize;
  UInt64 _fileSize;
  bool _rvz;

  // the chunk decoded last
  bool _chunkOk;
  UInt32 _chunkGroup;
  UInt32 _chunkLen;
  UInt64 _chunkPos;
  bool _chunkInPart;
  CByteBuffer _chunk;
  std::vector<CException> _exceptions;
  CByteBuffer _packed;
  CByteBuffer _temp;

  // the 2 MiB of a partition encrypted last
  size_t _groupPart;
  UInt32 _groupIndex;
  CAlignedBuffer _group;

  void Close2() Z7_override
  {
    _parts.clear();
    _raws.clear();
    _groups.clear();
    _exceptions.clear();
    _chunk.Free();
    _packed.Free();
    _temp.Free();
    _group.Free();
  }

  bool Decompress(unsigned method, const Byte *src, size_t srcSize, Byte *dest, size_t destSize, size_t &written);
  HRESULT ReadTable(UInt64 pos, UInt32 packSize, CByteBuffer &table);
  bool ReadExceptions(const Byte *p, size_t size, unsigned numLists, bool limit, size_t &used);
  bool UnpackJunk(const Byte *p, size_t size, UInt64 pos, Byte *dest, size_t destSize);
  HRESULT GetChunk(UInt32 group, UInt32 len, UInt64 pos, bool inPart);
  HRESULT GetGroup(size_t part, UInt32 index);
  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
public:
  HRESULT ReadBlock(UInt64 index, Byte *dest) Z7_override;
};

// up to (destSize) bytes
bool CHandler::Decompress(unsigned method, const Byte *src, size_t srcSize, Byte *dest, size_t destSize, size_t &written)
{
  written = 0;
  switch (method)
  {
    case kNone:
      if (srcSize > destSize)
        return false;
      memcpy(dest, src, srcSize);
      written = srcSize;
      return true;
    case kBzip2:
    {
      unsigned n = (unsigned)destSize;
      if (BZ2_bzBuffToBuffDecompress((char *)dest, &n, (char *)const_cast<Byte *>(src), (unsigned)srcSize, 0, 0) != BZ_OK)
        return false;
      written = n;
      return true;
    }
    case kLzma:
    case kLzma2:
    {
      SizeT outLen = destSize, inLen = srcSize;
      ELzmaStatus status;
      SRes res;
      if (method == kLzma)
      {
        if (_propsSize < LZMA_PROPS_SIZE)
          return false;
        res = LzmaDecode(dest, &outLen, src, &inLen, _props, LZMA_PROPS_SIZE, LZMA_FINISH_ANY, &status, &g_Alloc);
      }
      else
      {
        if (_propsSize < 1)
          return false;
        res = Lzma2Decode(dest, &outLen, src, &inLen, _props[0], LZMA_FINISH_ANY, &status, &g_Alloc);
      }
      written = outLen;
      // there may be no end mark: the caller knows the size
      return res == SZ_OK || res == SZ_ERROR_INPUT_EOF;
    }
    case kZstd:
    {
      const size_t n = ZSTD_decompress(dest, destSize, src, srcSize);
      if (ZSTD_isError(n))
        return false;
      written = n;
      return true;
    }
    default: return false;
  }
}

// PURGE: pieces at their offsets, zeros between, and a SHA-1 (over what is
// before (src) too, from (start) on)
static bool Purge(const Byte *start, const Byte *src, size_t srcSize, Byte *dest, size_t destSize)
{
  if (srcSize < SHA1_DIGEST_SIZE)
    return false;
  srcSize -= SHA1_DIGEST_SIZE;
  if (!Sha1Is(start, (size_t)(src - start) + srcSize, src + srcSize))
    return false;
  memset(dest, 0, destSize);
  while (srcSize != 0)
  {
    if (srcSize < 8)
      return false;
    const UInt32 offset = GetBe32(src);
    const UInt32 size = GetBe32(src + 4);
    src += 8;
    srcSize -= 8;
    if (size > srcSize || offset > destSize || size > destSize - offset)
      return false;
    memcpy(dest + offset, src, size);
    src += size;
    srcSize -= size;
  }
  return true;
}

// a table, compressed as the chunks are; (table) has its size
HRESULT CHandler::ReadTable(UInt64 pos, UInt32 packSize, CByteBuffer &table)
{
  if (table.Size() == 0)
    return S_OK;
  if (pos > _fileSize || packSize > _fileSize - pos)
    return S_FALSE;
  CByteBuffer packed(packSize);
  RINOK(ReadAt(_stream, pos, packed, packSize))
  if (_compression == kPurge)
    return Purge(packed, packed, packSize, table, table.Size()) ? S_OK : S_FALSE;
  size_t written;
  return Decompress(_compression, packed, packSize, table, table.Size(), written)
      && written == table.Size() ? S_OK : S_FALSE;
}

bool CHandler::ReadExceptions(const Byte *p, size_t size, unsigned numLists, bool limit, size_t &used)
{
  used = 0;
  for (unsigned list = 0; list < numLists; list++)
  {
    if (size - used < 2)
      return false;
    const unsigned num = ((unsigned)p[used] << 8) | p[used + 1];
    used += 2;
    if ((size - used) / 22 < num || (limit && num > kMaxExceptions))
      return false;
    for (unsigned i = 0; i < num; i++, used += 22)
    {
      CException e;
      const UInt32 offset = ((UInt32)p[used] << 8) | p[used + 1];
      e.Sector = list * kGroupSectors + offset / kSectorHashes;
      e.Offset = offset % kSectorHashes;
      if (e.Offset > kSectorHashes - SHA1_DIGEST_SIZE)
        return false;
      memcpy(e.Hash, p + used + 2, SHA1_DIGEST_SIZE);
      _exceptions.push_back(e);
    }
  }
  return true;
}

bool CHandler::UnpackJunk(const Byte *p, size_t size, UInt64 pos, Byte *dest, size_t destSize)
{
  size_t done = 0;
  while (size != 0)
  {
    if (size < 4)
      return false;
    const UInt32 v = GetBe32(p);
    const UInt32 n = v & 0x7FFFFFFF;
    p += 4;
    size -= 4;
    if (n > destSize - done)
      return false;
    if (v & 0x80000000)
    {
      if (size < CJunk::kSeedSize)
        return false;
      CJunk junk;
      junk.Init(p, (size_t)((pos + done) % kSectorSize));
      junk.Fill(dest + done, n);
      p += CJunk::kSeedSize;
      size -= CJunk::kSeedSize;
    }
    else
    {
      if (n > size)
        return false;
      memcpy(dest + done, p, n);
      p += n;
      size -= n;
    }
    done += n;
  }
  return done == destSize;
}

// group (group) into _chunk: (len) bytes, which start at (pos) in the disc
// or in the partition's data
HRESULT CHandler::GetChunk(UInt32 group, UInt32 len, UInt64 pos, bool inPart)
{
  if (_chunkOk && _chunkGroup == group && _chunkLen == len && _chunkPos == pos && _chunkInPart == inPart)
    return S_OK;
  _chunkOk = false;
  _exceptions.clear();
  if (group >= _groups.size())
    return S_FALSE;
  const CGroup &g = _groups[group];
  _chunk.AllocAtLeast(len);
  const UInt32 size = _rvz ? g.Size & 0x7FFFFFFF : g.Size;
  if (size == 0)
    memset(_chunk, 0, len);
  else
  {
    const UInt64 offset = (UInt64)g.Offset4 * 4;
    if (offset > _fileSize || size > _fileSize - offset || size > _chunkSize + _chunkSize / 2 + (1 << 20))
      return S_FALSE;
    _packed.AllocAtLeast(size);
    RINOK(ReadAt(_stream, offset, _packed, size))
    const Byte *p = _packed;
    size_t rem = size;
    const unsigned method = _rvz && (g.Size & 0x80000000) == 0 ? (unsigned)kNone : _compression;
    const unsigned numLists = inPart ? MyMax(_chunkSize / kGroupSize, (UInt32)1) : 0;
    const bool plain = method == kNone || method == kPurge;
    if (numLists != 0 && plain)
    {
      size_t used;
      if (!ReadExceptions(p, rem, numLists, false, used))
        return S_FALSE;
      used = (used + 3) & ~(size_t)3;
      if (used > rem)
        return S_FALSE;
      p += used;
      rem -= used;
    }
    if (method == kPurge)
    {
      if (!Purge(_packed, p, rem, _chunk, len))
        return S_FALSE;
      rem = 0;
    }
    else
    {
      if (!plain)
      {
        const UInt32 packed = _rvz ? g.Packed : 0;
        if (packed > 2 * (UInt64)_chunkSize)
          return S_FALSE;
        const size_t cap = (size_t)(packed != 0 ? packed : len) + (size_t)numLists * (2 + kMaxExceptions * 22);
        _temp.AllocAtLeast(cap);
        size_t written;
        if (!Decompress(method, p, rem, _temp, cap, written))
          return S_FALSE;
        p = _temp;
        rem = written;
        if (numLists != 0)
        {
          size_t used;
          if (!ReadExceptions(p, rem, numLists, true, used))
            return S_FALSE;
          p += used;
          rem -= used;
        }
      }
      if (_rvz && g.Packed != 0)
      {
        if (!UnpackJunk(p, rem, pos, _chunk, len))
          return S_FALSE;
      }
      else
      {
        if (rem < len)
          return S_FALSE;
        memcpy(_chunk, p, len);
      }
    }
  }
  _chunkGroup = group;
  _chunkLen = len;
  _chunkPos = pos;
  _chunkInPart = inPart;
  _chunkOk = true;
  return S_OK;
}

// 64 sectors of a partition, as on the disc. In each, the hashes first:
//   000  H0: the SHA-1 of each 400 bytes of its data (31)
//   280  H1: of the H0s of each of its 8 sectors
//   340  H2: of the H1s of each of the 8 times 8 sectors
HRESULT CHandler::GetGroup(size_t partIndex, UInt32 index)
{
  if (_groupPart == partIndex && _groupIndex == index)
    return S_OK;
  _groupPart = (size_t)(ptrdiff_t)-1;
  if (_group.Size() != kGroupSize)
  {
    _group.Alloc(kGroupSize);
    if (!_group.IsAllocated())
      return E_OUTOFMEMORY;
  }
  Byte *b = _group;
  memset(b, 0, kGroupSize);
  const CPart &part = _parts[partIndex];
  const UInt32 perChunk = _chunkSize / kSectorSize;
  std::vector<CException> exceptions;
  unsigned numSectors = 0;
  for (unsigned s = 0; s < kGroupSectors; s++)
  {
    const UInt64 sector64 = (UInt64)part.Data[0].First + (UInt64)index * kGroupSectors + s;
    if (sector64 > 0xFFFFFFFF)
      break;
    const UInt32 sector = (UInt32)sector64;
    const CPartData *d = part.Data[0].Has(sector) ? &part.Data[0] : part.Data[1].Has(sector) ? &part.Data[1] : NULL;
    if (!d)
      continue;
    const UInt32 rel = sector - d->First;
    const UInt32 chunk = rel / perChunk;
    const UInt32 inChunk = rel % perChunk;
    if (chunk >= d->NumGroups)
      return S_FALSE;
    const UInt32 chunkSectors = MyMin(perChunk, d->Num - chunk * perChunk);
    const UInt64 pos = (UInt64)(sector - inChunk - part.Data[0].First) * kSectorData;
    RINOK(GetChunk(d->Group + chunk, chunkSectors * kSectorData, pos, true))
    memcpy(b + (size_t)s * kSectorSize + kSectorHashes, (const Byte *)_chunk + (size_t)inChunk * kSectorData, kSectorData);
    for (const CException &e: _exceptions)
      if (e.Sector == inChunk)
      {
        exceptions.push_back(e);
        exceptions.back().Sector = s;
      }
    numSectors = s + 1;
  }

  Byte h1[kGroupSectors][SHA1_DIGEST_SIZE];
  Byte h2[8][SHA1_DIGEST_SIZE];
  for (unsigned s = 0; s < kGroupSectors; s++)
  {
    Byte *p = b + (size_t)s * kSectorSize;
    for (unsigned i = 0; i < 31; i++)
      Sha1(p + (i + 1) * kSectorHashes, kSectorHashes, p + i * SHA1_DIGEST_SIZE);
    Sha1(p, 31 * SHA1_DIGEST_SIZE, h1[s]);
  }
  for (unsigned i = 0; i < 8; i++)
    Sha1(h1[i * 8], 8 * SHA1_DIGEST_SIZE, h2[i]);
  for (unsigned s = 0; s < kGroupSectors; s++)
  {
    Byte *p = b + (size_t)s * kSectorSize;
    memcpy(p + 0x280, h1[s / 8 * 8], 8 * SHA1_DIGEST_SIZE);
    memcpy(p + 0x340, h2, sizeof(h2));
  }
  for (const CException &e: exceptions)
    memcpy(b + (size_t)e.Sector * kSectorSize + e.Offset, e.Hash, SHA1_DIGEST_SIZE);

  if (_discHead[0x61] == 0)       // else a disc for development, not encrypted
  {
    MY_ALIGN(16) UInt32 aes[AES_NUM_IVMRK_WORDS];
    Aes_SetKey_Enc(aes + 4, part.Key, 16);
    static const Byte k_Zeros[AES_BLOCK_SIZE] = { 0 };
    for (unsigned s = 0; s < numSectors; s++)
    {
      Byte *p = b + (size_t)s * kSectorSize;
      AesCbc_Init(aes, k_Zeros);
      g_AesCbc_Encode(aes, p, kSectorHashes / AES_BLOCK_SIZE);
      // the data's IV is in the encrypted hashes
      Byte iv[AES_BLOCK_SIZE];
      memcpy(iv, p + 0x3D0, sizeof(iv));
      AesCbc_Init(aes, iv);
      g_AesCbc_Encode(aes, p + kSectorHashes, kSectorData / AES_BLOCK_SIZE);
    }
  }
  _groupPart = partIndex;
  _groupIndex = index;
  return S_OK;
}

HRESULT CHandler::ReadBlock(UInt64 index, Byte *dest)
{
  const UInt32 sector = (UInt32)index;
  for (size_t i = 0; i < _parts.size(); i++)
  {
    const CPart &p = _parts[i];
    if (!p.Data[0].Has(sector) && !p.Data[1].Has(sector))
      continue;
    const UInt32 rel = sector - p.Data[0].First;
    RINOK(GetGroup(i, rel / kGroupSectors))
    memcpy(dest, (const Byte *)_group + (size_t)(rel % kGroupSectors) * kSectorSize, kSectorSize);
    return S_OK;
  }
  memset(dest, 0, kSectorSize);
  const UInt64 pos = index * kSectorSize;
  for (const CRaw &r: _raws)
  {
    if (pos < r.Start || pos >= r.End)
      continue;
    const UInt64 rel = pos - r.Start;
    const UInt64 chunk = rel / _chunkSize;
    if (chunk >= r.NumGroups)
      return S_FALSE;
    const UInt64 chunkPos = r.Start + chunk * _chunkSize;
    const UInt32 len = (UInt32)MyMin((UInt64)_chunkSize, r.End - chunkPos);
    RINOK(GetChunk(r.Group + (UInt32)chunk, len, chunkPos, false))
    const UInt32 offset = (UInt32)(pos - chunkPos);
    memcpy(dest, (const Byte *)_chunk + offset, MyMin(kSectorSize, len - offset));
    break;
  }
  if (index == 0)
    memcpy(dest, _discHead, sizeof(_discHead));
  return S_OK;
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *callback)
{
  _chunkOk = false;
  _groupPart = (size_t)(ptrdiff_t)-1;
  RINOK(StreamSize(stream, _fileSize))
  Byte h[kHeadSize];
  RINOK(ReadAt(stream, 0, h, sizeof(h)))
  _rvz = memcmp(h, "RVZ\x01", 4) == 0;
  if ((!_rvz && memcmp(h, "WIA\x01", 4) != 0) || !Sha1Is(h, 0x34, h + 0x34))
    return S_FALSE;
  // a file that needs a newer reader than version 1.0
  if (GetBe32(h + 8) > 0x01000000)
    return S_FALSE;
  const UInt32 discSize = GetBe32(h + 0xC);
  if (discSize < kDiscSize - 7 || discSize > (1 << 16))
    return S_FALSE;
  CByteBuffer disc(MyMax(discSize, (UInt32)kDiscSize));
  memset(disc, 0, disc.Size());
  RINOK(ReadAt(stream, kHeadSize, disc, discSize))
  const Byte *d = disc;
  if (!Sha1Is(d, discSize, h + 0x10))
    return S_FALSE;
  _size = GetBe64(h + 0x24);
  _phySize = GetBe64(h + 0x2C);
  if (_size == 0 || _size > ((UInt64)1 << 40))
    return S_FALSE;
  if (_phySize > _fileSize)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    _phySize = _fileSize;
  }
  _compression = GetBe32(d + 4);
  _chunkSize = GetBe32(d + 0xC);
  memcpy(_discHead, d + 0x10, sizeof(_discHead));
  _propsSize = MyMin((unsigned)d[0xD4], 7u);
  memcpy(_props, d + 0xD5, 7);
  if (_compression > (_rvz ? (unsigned)kZstd : (unsigned)kLzma2) || (_rvz && _compression == kPurge))
    return S_FALSE;
  if (_chunkSize == 0 || _chunkSize > kMaxChunk
      || (_chunkSize % kGroupSize != 0
        && (!_rvz || _chunkSize < kSectorSize || _chunkSize > kGroupSize || (_chunkSize & (_chunkSize - 1)) != 0)))
    return S_FALSE;

  const UInt32 numParts = GetBe32(d + 0x90);
  const UInt32 partSize = GetBe32(d + 0x94);
  if (numParts > 4096 || (numParts != 0 && (partSize == 0 || partSize > 4096)))
    return S_FALSE;
  if (numParts != 0)
  {
    CByteBuffer t((size_t)numParts * partSize);
    RINOK(ReadAt(stream, GetBe64(d + 0x98), t, t.Size()))
    if (!Sha1Is(t, t.Size(), d + 0xA0))
      return S_FALSE;
    for (UInt32 i = 0; i < numParts; i++)
    {
      Byte p[kPartSize];
      memset(p, 0, sizeof(p));
      memcpy(p, (const Byte *)t + (size_t)i * partSize, MyMin(partSize, (UInt32)kPartSize));
      CPart part;
      memcpy(part.Key, p, 16);
      for (unsigned k = 0; k < 2; k++)
      {
        const Byte *q = p + 16 + k * 16;
        CPartData &pd = part.Data[k];
        pd.First = GetBe32(q);
        pd.Num = GetBe32(q + 4);
        pd.Group = GetBe32(q + 8);
        pd.NumGroups = GetBe32(q + 12);
      }
      // the second goes on from the first
      if (part.Data[1].Num != 0 && part.Data[1].First < part.Data[0].First)
        return S_FALSE;
      _parts.push_back(part);
    }
  }
  const UInt32 numRaws = GetBe32(d + 0xB4);
  const UInt32 numGroups = GetBe32(d + 0xC4);
  if (numRaws > (1 << 16) || numGroups > (1 << 24))
    return S_FALSE;
  {
    CByteBuffer t((size_t)numRaws * 24);
    RINOK(ReadTable(GetBe64(d + 0xB8), GetBe32(d + 0xC0), t))
    for (UInt32 i = 0; i < numRaws; i++)
    {
      const Byte *p = (const Byte *)t + (size_t)i * 24;
      CRaw r;
      r.Start = GetBe64(p);
      const UInt64 size = GetBe64(p + 8);
      if (r.Start > ((UInt64)1 << 40) || size > ((UInt64)1 << 40))
        return S_FALSE;
      r.End = r.Start + size;
      r.Start &= ~(UInt64)(kSectorSize - 1);
      r.Group = GetBe32(p + 16);
      r.NumGroups = GetBe32(p + 20);
      _raws.push_back(r);
    }
  }
  {
    const unsigned groupSize = _rvz ? 12 : 8;
    CByteBuffer t((size_t)numGroups * groupSize);
    RINOK(ReadTable(GetBe64(d + 0xC8), GetBe32(d + 0xD0), t))
    _groups.resize(numGroups);
    for (UInt32 i = 0; i < numGroups; i++)
    {
      const Byte *p = (const Byte *)t + (size_t)i * groupSize;
      _groups[i].Offset4 = GetBe32(p);
      _groups[i].Size = GetBe32(p + 4);
      _groups[i].Packed = _rvz ? GetBe32(p + 8) : 0;
    }
  }
  _blockSize = kSectorSize;
  _name = IsoName(callback);
  static const char * const k_Methods[] = { "Copy", "Purge", "BZip2", "LZMA", "LZMA2", "ZSTD" };
  _method = k_Methods[_compression];
  return S_OK;
}

static const Byte k_Signature[] = { 4, 'W', 'I', 'A', 1, 4, 'R', 'V', 'Z', 1 };
REGISTER_ARC_I("WIA", "wia rvz", NULL, 0x97, k_Signature, 0, NArcInfoFlags::kMultiSignature, NULL)

}

// ---------- GCZ ----------

namespace NGcz {

class CHandler Z7_final: public CBlockHandler
{
  CByteBuffer _table;     // offsets (64 bits), then Adler-32s
  UInt32 _num;
  UInt64 _dataPos;
  UInt64 _dataSize;
  CByteBuffer _packed;

  void Close2() Z7_override { _table.Free(); _packed.Free(); }

  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override
  {
    Byte h[32];
    UInt64 fileSize;
    RINOK(StreamSize(stream, fileSize))
    RINOK(ReadAt(stream, 0, h, sizeof(h)))
    if (memcmp(h, k_Signature, sizeof(k_Signature)) != 0)
      return S_FALSE;
    _dataSize = GetLe64(h + 8);
    _size = GetLe64(h + 16);
    const UInt32 bs = GetLe32(h + 24);
    _num = GetLe32(h + 28);
    if (_size == 0 || _size > ((UInt64)1 << 40) || bs < 0x200 || bs > (1 << 26)
        || (_size + bs - 1) / bs != _num || (UInt64)_num * 12 > fileSize - sizeof(h))
      return S_FALSE;
    _table.Alloc((size_t)_num * 12);
    RINOK(ReadAt(stream, sizeof(h), _table, _table.Size()))
    _dataPos = sizeof(h) + _table.Size();
    if (_dataSize > fileSize - _dataPos)
      _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    _phySize = MyMin(_dataPos + MyMin(_dataSize, fileSize), fileSize);
    _packed.Alloc(bs);
    _blockSize = bs;
    _name = IsoName(callback);
    _method = "Deflate";
    return S_OK;
  }

public:
  static const Byte k_Signature[4];

  HRESULT ReadBlock(UInt64 index, Byte *dest) Z7_override
  {
    if (index >= _num)
      return S_FALSE;
    const size_t i = (size_t)index;
    const UInt64 kPlain = (UInt64)1 << 63;
    const UInt64 v = GetLe64((const Byte *)_table + i * 8);
    const UInt64 start = v & ~kPlain;
    const UInt64 end = i + 1 < _num ? GetLe64((const Byte *)_table + (i + 1) * 8) & ~kPlain : _dataSize;
    if (end <= start || end - start > _blockSize || start > ((UInt64)1 << 40))
      return S_FALSE;
    const size_t len = (size_t)(end - start);
    const size_t expected = (size_t)MyMin((UInt64)_blockSize, _size - index * _blockSize);
    RINOK(ReadAt(_stream, _dataPos + start, _packed, len))
    if ((UInt32)adler32(1, _packed, (uInt)len) != GetLe32((const Byte *)_table + (size_t)_num * 8 + i * 4))
      return S_FALSE;
    if (v & kPlain)
    {
      if (len < expected)
        return S_FALSE;
      memcpy(dest, _packed, len);
      return S_OK;
    }
    size_t written = 0;
    RINOK(Inflate(_packed, len, dest, _blockSize, 15, &written))
    return written >= expected ? S_OK : S_FALSE;
  }
};

const Byte CHandler::k_Signature[4] = { 0x01, 0xC0, 0x0B, 0xB1 };
REGISTER_ARC_I("GCZ", "gcz", NULL, 0x99, CHandler::k_Signature, 0, 0, NULL)

}

// ---------- WBFS ----------

namespace NWbfs {

static const UInt32 kMaxSectors = 143432 * 2;     // of a dual-layer disc

// files read as one
Z7_CLASS_IMP_IInStream(CJoinedStream)
  struct CPiece
  {
    CMyComPtr<IInStream> Stream;
    UInt64 Start;
    UInt64 Size;
  };
  CObjectVector<CPiece> _pieces;
  UInt64 _pos;
public:
  UInt64 Size;

  CJoinedStream(): _pos(0), Size(0) {}
  void Add(IInStream *stream, UInt64 size)
  {
    CPiece &p = _pieces.AddNew();
    p.Stream = stream;
    p.Start = Size;
    p.Size = size;
    Size += size;
  }
};

Z7_COM7F_IMF(CJoinedStream::Read(void *data, UInt32 size, UInt32 *processedSize))
{
  if (processedSize)
    *processedSize = 0;
  FOR_VECTOR (i, _pieces)
  {
    const CPiece &p = _pieces[i];
    if (_pos < p.Start || _pos - p.Start >= p.Size)
      continue;
    const UInt64 offset = _pos - p.Start;
    size = (UInt32)MyMin((UInt64)size, p.Size - offset);
    RINOK(InStream_SeekSet(p.Stream, offset))
    UInt32 got = 0;
    const HRESULT res = p.Stream->Read(data, size, &got);
    _pos += got;
    if (processedSize)
      *processedSize = got;
    return res;
  }
  return S_OK;
}

Z7_COM7F_IMF(CJoinedStream::Seek(Int64 offset, UInt32 seekOrigin, UInt64 *newPosition))
{
  switch (seekOrigin)
  {
    case STREAM_SEEK_SET: break;
    case STREAM_SEEK_CUR: offset += (Int64)_pos; break;
    case STREAM_SEEK_END: offset += (Int64)Size; break;
    default: return STG_E_INVALIDFUNCTION;
  }
  if (offset < 0)
    return HRESULT_WIN32_ERROR_NEGATIVE_SEEK;
  _pos = (UInt64)offset;
  if (newPosition)
    *newPosition = _pos;
  return S_OK;
}

class CHandler Z7_final: public CBlockHandler
{
  std::vector<UInt32> _map;       // the block of each block, or 0
  CMyComPtr<IInStream> _all;

  void Close2() Z7_override { _map.clear(); _all.Release(); }

  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override
  {
    Byte h[12];
    RINOK(ReadAt(stream, 0, h, sizeof(h)))
    if (memcmp(h, "WBFS", 4) != 0 || h[8] < 9 || h[8] > 16 || h[9] < 15 || h[9] > 26)
      return S_FALSE;
    const UInt32 hdSector = (UInt32)1 << h[8];
    const UInt32 block = (UInt32)1 << h[9];
    UInt64 fileSize;
    RINOK(StreamSize(stream, fileSize))
    _phySize = fileSize;

    // it is split on file systems without large files: .wbf1, .wbf2 ...
    const UInt64 total = (UInt64)GetBe32(h + 4) * hdSector;
    _all = stream;
    if (total > fileSize)
    {
      CJoinedStream *joined = new CJoinedStream;
      _all = joined;
      joined->Add(stream, fileSize);
      const UString name = GetArcName(callback);
      for (unsigned i = 1; i <= 9 && joined->Size < total && !name.IsEmpty(); i++)
      {
        char ext[8] = "wbf0";
        ext[3] = (char)('0' + i);
        CMyComPtr<IInStream> next;
        RINOK(OpenSibling(callback, ReplaceExtension(name, ext), NULL, next))
        if (!next)
          break;
        UInt64 size;
        RINOK(StreamSize(next, size))
        joined->Add(next, size);
      }
      if (joined->Size < total)
        _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    }

    // which places for discs are taken: the first one, as a file holds one
    CByteBuffer discs(hdSector - 12);
    RINOK(ReadAt(_all, 12, discs, discs.Size()))
    size_t disc = 0;
    while (disc < discs.Size() && discs[disc] == 0)
      disc++;
    if (disc == discs.Size())
      return S_FALSE;
    const UInt32 num = kMaxSectors >> (h[9] - 15);
    const UInt32 infoSize = (0x100 + num * 2 + hdSector - 1) & ~(hdSector - 1);
    CByteBuffer info(0x100 + (size_t)num * 2);
    RINOK(ReadAt(_all, hdSector + (UInt64)disc * infoSize, info, info.Size()))
    _map.resize(num);
    UInt32 used = 0;
    for (UInt32 i = 0; i < num; i++)
    {
      _map[i] = GetBe16((const Byte *)info + 0x100 + (size_t)i * 2);
      if (_map[i] != 0)
        used = i + 1;
    }
    if (used == 0)
      return S_FALSE;
    _map.resize(used);
    // up to the last block, but not past the end of the disc it's from
    const UInt64 last = (UInt64)(used - 1) * block;
    _size = last + block;
    const bool gameCube = GetBe32((const Byte *)info + 0x1C) == 0xC2339F3D;
    const UInt64 kSizes[] = { gameCube ? kMiniDvdSize : kSingleLayerSize, kSingleLayerSize, kDualLayerSize };
    for (const UInt64 s: kSizes)
      if (last < s)
      {
        _size = MyMin(_size, s);
        break;
      }
    _blockSize = block;
    _name = IsoName(callback);
    _method = "Copy";
    return S_OK;
  }

public:
  HRESULT ReadBlock(UInt64 index, Byte *dest) Z7_override
  {
    if (index >= _map.size())
      return S_FALSE;
    const UInt32 b = _map[(size_t)index];
    if (b == 0)
    {
      memset(dest, 0, _blockSize);
      return S_OK;
    }
    return ReadAt(_all, (UInt64)b * _blockSize, dest,
        (size_t)MyMin((UInt64)_blockSize, _size - index * _blockSize));
  }
};

static const Byte k_Signature[] = { 'W', 'B', 'F', 'S' };
REGISTER_ARC_I("WBFS", "wbfs", NULL, 0x98, k_Signature, 0, 0, NULL)

}

}}
