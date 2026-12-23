// AndroidPayload.cpp -- 7zfm-qt: payload.bin of Android's A/B updates (OTA
// zips hold it stored, so it opens in place), after AOSP's
// system/update_engine/update_metadata.proto (Apache License 2.0):
//
//   "CrAU", then big-endian: the format version (2), the manifest's size,
//   the size of its signature; the manifest (a DeltaArchiveManifest
//   protobuf), the signature, and the data that the manifest's offsets
//   count from.
//
// The manifest lists partitions, each a list of operations that fill
// extents of blocks: with attached data (stored, bzip2 or xz) or zeros. Each
// partition shows as an image, checked by the SHA-256 of the whole.
//
// An incremental update also has operations that patch the partition on the
// phone. Those need the old image, so such a partition is listed, as
// "Delta", but can't be extracted.

#include "Common/ComTry.h"
#include "Common/MyBuffer.h"

#include "7zip/Common/RegisterArc.h"

#include "common/ItemArchive.h"

#include "C/Alloc.h"
#include "C/Xz.h"

#include <bzlib.h>

#include <algorithm>
#include <string.h>
#include <vector>

namespace NArchive {
namespace NAndroidPayload {

using namespace NItemArc;

static const unsigned kHeaderSize = 4 + 8 + 8 + 4;
static const UInt64 kMaxManifest = (UInt64)1 << 28;
static const UInt64 kHoleBlock = (UInt64)(Int64)-1;

// ---------- the little of protobuf's encoding this needs ----------

class CProto
{
  const Byte *_p, *_end;
public:
  unsigned Field;
  unsigned Wire;
  UInt64 Value;             // of a varint
  const Byte *Data;         // of a length-delimited field
  size_t Size;
  bool Error;

  CProto(const Byte *p, size_t size): _p(p), _end(p + size), Field(0), Wire(0),
      Value(0), Data(NULL), Size(0), Error(false) {}

  bool Varint(UInt64 &v)
  {
    v = 0;
    for (unsigned shift = 0; shift < 64; shift += 7)
    {
      if (_p == _end)
        return false;
      const Byte b = *_p++;
      v |= (UInt64)(b & 0x7F) << shift;
      if ((b & 0x80) == 0)
        return true;
    }
    return false;
  }

  // the next field; false at the end, or with Error set
  bool Next()
  {
    if (_p == _end)
      return false;
    UInt64 tag;
    Error = true;
    if (!Varint(tag))
      return false;
    Field = (unsigned)(tag >> 3);
    Wire = (unsigned)(tag & 7);
    Data = NULL;
    Size = 0;
    Value = 0;
    switch (Wire)
    {
      case 0:
        if (!Varint(Value))
          return false;
        break;
      case 1:
      case 5:
        Size = (Wire == 1) ? 8 : 4;
        break;
      case 2:
      {
        UInt64 n;
        if (!Varint(n) || n > (UInt64)(_end - _p))
          return false;
        Size = (size_t)n;
        break;
      }
      default: return false;
    }
    if (Size > (size_t)(_end - _p))
      return false;
    Data = _p;
    _p += Size;
    Error = false;
    return true;
  }
};

// ---------- the handler ----------

enum
{
  kOp_Replace = 0,
  kOp_ReplaceBz = 1,
  kOp_Zero = 6,
  kOp_Discard = 7,
  kOp_ReplaceXz = 8
};

struct COp
{
  UInt64 Offset;      // in the file
  UInt64 PackSize;
  UInt64 Size;        // of its extents
  UInt32 Type;
};

struct CExtent
{
  UInt64 Dest;        // all in bytes
  UInt64 Size;
  UInt64 InOp;        // where it is in what the operation unpacks to
  size_t Op;

  bool operator<(const CExtent &e) const { return Dest < e.Dest; }
};

class CHandler Z7_final: public CHandlerBase
{
  std::vector<COp> _ops;
  // what a piece is of its operation, by CPiece::Aux
  struct CSlice { size_t Op; UInt64 InOp; };
  std::vector<CSlice> _slices;
  CByteBuffer _temp;

  UInt64 _dataStart;
  UInt64 _fileSize;
  UInt64 _end;
  UInt32 _blockSize;

  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
  HRESULT LoadPieces(unsigned index) Z7_override
    { return _items[index].Aux != 0 ? k_Hr_Unsupported : S_OK; }
  void Close2() Z7_override { _ops.clear(); _slices.clear(); _temp.Free(); }
  bool AddOperation(const Byte *p, size_t size, std::vector<CExtent> &extents, bool &delta);
  bool AddPartition(const Byte *p, size_t size);
public:
  HRESULT DecodePiece(const CItem &item, const CPiece &piece, CByteBuffer &packed, Byte *dest) Z7_override;
};

bool CHandler::AddOperation(const Byte *p, size_t size, std::vector<CExtent> &extents, bool &delta)
{
  COp op;
  op.Offset = op.PackSize = op.Size = 0;
  op.Type = 0;
  const size_t first = extents.size();
  CProto m (p, size);
  while (m.Next())
  {
    if (m.Field == 1 && m.Wire == 0) op.Type = (UInt32)m.Value;
    else if (m.Field == 2 && m.Wire == 0) op.Offset = m.Value;
    else if (m.Field == 3 && m.Wire == 0) op.PackSize = m.Value;
    else if (m.Field == 6 && m.Wire == 2)
    {
      UInt64 start = 0, num = 0;
      CProto e (m.Data, m.Size);
      while (e.Next())
      {
        if (e.Field == 1 && e.Wire == 0) start = e.Value;
        else if (e.Field == 2 && e.Wire == 0) num = e.Value;
      }
      const UInt64 limit = ((UInt64)1 << 50) / _blockSize;
      if (e.Error || start == kHoleBlock || start > limit || num > limit)
        return false;
      CExtent x;
      x.Dest = start * _blockSize;
      x.Size = num * _blockSize;
      x.InOp = op.Size;
      x.Op = _ops.size();
      op.Size += x.Size;
      if (op.Size > ((UInt64)1 << 50))
        return false;
      if (num != 0)
        extents.push_back(x);
    }
  }
  if (m.Error)
    return false;
  switch (op.Type)
  {
    case kOp_Zero:
    case kOp_Discard:
      op.PackSize = 0;
      break;
    case kOp_Replace:
    case kOp_ReplaceBz:
    case kOp_ReplaceXz:
      if (op.Offset > ((UInt64)1 << 60) || op.PackSize > ((UInt64)1 << 60))
        return false;
      op.Offset += _dataStart;
      _end = MyMax(_end, op.Offset + op.PackSize);
      break;
    default:
      // copies or patches the old partition
      delta = true;
      extents.resize(first);
      return true;
  }
  _ops.push_back(op);
  return true;
}

bool CHandler::AddPartition(const Byte *p, size_t size)
{
  CItem item;
  UInt64 partSize = 0;
  bool sizeDefined = false, delta = false;
  std::vector<CExtent> extents;
  const size_t firstOp = _ops.size();
  CProto m (p, size);
  while (m.Next())
  {
    if (m.Wire != 2)
      continue;
    if (m.Field == 1)
      item.Path = NameField(m.Data, m.Size, false);
    else if (m.Field == 7)
    {
      CProto info (m.Data, m.Size);
      while (info.Next())
      {
        if (info.Field == 1 && info.Wire == 0)
        {
          partSize = info.Value;
          sizeDefined = true;
        }
        else if (info.Field == 2 && info.Wire == 2 && info.Size == 32)
        {
          item.Sha256.CopyFrom(info.Data, 32);
          item.CheckType = kCheck_Sha256;
        }
      }
      if (info.Error)
        return false;
    }
    else if (m.Field == 8)
    {
      if (!AddOperation(m.Data, m.Size, extents, delta))
        return false;
    }
    else if ((m.Field == 11 || m.Field == 15) && m.Size != 0)
    {
      // the phone makes the verity tree or the error correction itself
      delta = true;
    }
  }
  if (m.Error || item.Path.IsEmpty() || partSize > ((UInt64)1 << 50))
    return false;
  item.Path += ".img";

  UInt64 packSize = 0;
  for (size_t i = firstOp; i < _ops.size(); i++)
    packSize += _ops[i].PackSize;

  if (delta)
  {
    item.Method = "Delta";
    item.CheckType = kCheck_None;
    item.Size = partSize;
    item.PackSize = packSize;
    item.Aux = 1;
    _items.Add(item);
    return true;
  }

  std::stable_sort(extents.begin(), extents.end());
  UInt64 pos = 0;
  bool xz = false, bz = false;
  for (const CExtent &x: extents)
  {
    if (x.Dest < pos)
      return false;                // written twice
    UInt64 len = x.Size;
    if (sizeDefined)
    {
      if (x.Dest >= partSize)
        break;
      len = MyMin(len, partSize - x.Dest);
    }
    if (x.Dest > pos)
      item.AddPiece(0, 0, x.Dest - pos, kMethod_Zero);
    pos = x.Dest + len;
    const COp &op = _ops[x.Op];
    if (op.Type == kOp_Zero || op.Type == kOp_Discard)
      item.AddPiece(0, 0, len, kMethod_Zero);
    else if (op.Type == kOp_Replace)
    {
      // the data may end before the last block does
      const UInt64 stored = x.InOp < op.PackSize ? MyMin(op.PackSize - x.InOp, len) : 0;
      if (stored != 0)
        item.AddPiece(op.Offset + x.InOp, stored, stored, kMethod_Stored);
      if (stored != len)
        item.AddPiece(0, 0, len - stored, kMethod_Zero);
    }
    else
    {
      (op.Type == kOp_ReplaceXz ? xz : bz) = true;
      CSlice s;
      s.Op = x.Op;
      s.InOp = x.InOp;
      item.AddPiece(op.Offset, op.PackSize, len, kMethod_Custom, _slices.size());
      _slices.push_back(s);
    }
  }
  if (sizeDefined && pos < partSize)
    item.AddPiece(0, 0, partSize - pos, kMethod_Zero);
  item.PackSize = packSize;
  item.Method = xz ? (bz ? "XZ BZip2" : "XZ") : (bz ? "BZip2" : "Copy");
  _items.Add(item);
  return true;
}

static HRESULT DecodeXz(const Byte *src, size_t srcSize, Byte *dest, size_t &destSize)
{
  CXzUnpacker xz;
  XzUnpacker_Construct(&xz, &g_Alloc);
  XzUnpacker_Init(&xz);
  SizeT outLen = destSize, inLen = srcSize;
  ECoderStatus status;
  const SRes res = XzUnpacker_CodeFull(&xz, dest, &outLen, src, &inLen, CODER_FINISH_END, &status);
  const bool finished = XzUnpacker_IsStreamWasFinished(&xz) != 0;
  XzUnpacker_Free(&xz);
  destSize = outLen;
  if (res == SZ_ERROR_MEM)
    return E_OUTOFMEMORY;
  if (res == SZ_ERROR_UNSUPPORTED)
    return k_Hr_Unsupported;
  return res == SZ_OK && finished ? S_OK : k_Hr_DataError;
}

HRESULT CHandler::DecodePiece(const CItem &, const CPiece &piece, CByteBuffer &packed, Byte *dest)
{
  const CSlice &s = _slices[(size_t)piece.Aux];
  const COp &op = _ops[s.Op];
  // most operations fill one extent; else unpack it all, and take the part
  const bool whole = (s.InOp == 0 && piece.Size == op.Size);
  if (!whole)
  {
    if (op.Size > ((UInt64)1 << 32))
      return k_Hr_Unsupported;
    _temp.AllocAtLeast((size_t)op.Size);
  }
  Byte *out = whole ? dest : (Byte *)_temp;
  size_t size = (size_t)op.Size;
  if (op.Type == kOp_ReplaceXz)
  {
    RINOK(DecodeXz(packed, packed.Size(), out, size))
  }
  else
  {
    if (size > 0xFFFFFFFF || packed.Size() > 0xFFFFFFFF)
      return k_Hr_Unsupported;
    unsigned n = (unsigned)size;
    if (BZ2_bzBuffToBuffDecompress((char *)out, &n, (char *)(Byte *)packed,
        (unsigned)packed.Size(), 0, 0) != BZ_OK)
      return k_Hr_DataError;
    size = n;
  }
  // the rest of the last block is zeros
  memset(out + size, 0, (size_t)op.Size - size);
  if (!whole)
    memcpy(dest, out + (size_t)s.InOp, (size_t)piece.Size);
  return S_OK;
}

static UInt64 GetBe64(const Byte *p) { return ((UInt64)GetBe32(p) << 32) | GetBe32(p + 4); }

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *)
{
  RINOK(GetStreamSize(stream, _fileSize))
  Byte h[kHeaderSize];
  if (_fileSize < sizeof(h))
    return S_FALSE;
  RINOK(ReadAt(stream, 0, h, sizeof(h)))
  if (memcmp(h, "CrAU", 4) != 0 || GetBe64(h + 4) != 2)
    return S_FALSE;
  const UInt64 manifestSize = GetBe64(h + 12);
  const UInt32 sigSize = GetBe32(h + 20);
  if (manifestSize == 0 || manifestSize > kMaxManifest
      || manifestSize > _fileSize - kHeaderSize
      || sigSize > _fileSize - kHeaderSize - manifestSize)
    return S_FALSE;
  CByteBuffer manifest((size_t)manifestSize);
  RINOK(ReadAt(stream, kHeaderSize, manifest, manifest.Size()))
  _dataStart = kHeaderSize + manifestSize + sigSize;
  _end = _dataStart;
  _blockSize = 4096;

  UInt32 minor = 0;
  UInt64 sigOffset = 0, sigsSize = 0;
  AString patchLevel;
  {
    CProto m (manifest, manifest.Size());
    while (m.Next())
    {
      if (m.Field == 3 && m.Wire == 0)
      {
        if (m.Value < 512 || m.Value > (1 << 24))
          return S_FALSE;
        _blockSize = (UInt32)m.Value;
      }
      else if (m.Field == 4 && m.Wire == 0) sigOffset = m.Value;
      else if (m.Field == 5 && m.Wire == 0) sigsSize = m.Value;
      else if (m.Field == 12 && m.Wire == 0) minor = (UInt32)m.Value;
      else if (m.Field == 18 && m.Wire == 2)
        patchLevel.SetFrom_CalcLen((const char *)m.Data, (unsigned)MyMin(m.Size, (size_t)64));
    }
    if (m.Error)
      return S_FALSE;
  }
  {
    CProto m (manifest, manifest.Size());
    while (m.Next())
      if (m.Field == 13 && m.Wire == 2)
        if (!AddPartition(m.Data, m.Size))
          return S_FALSE;
  }
  if (_items.IsEmpty())
    return S_FALSE;
  if (sigsSize != 0 && sigOffset < _fileSize && sigsSize < _fileSize)
    _end = MyMax(_end, _dataStart + sigOffset + sigsSize);
  if (_end > _fileSize)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    _end = _fileSize;
  }
  _phySize = _end;
  AString s (minor == 0 ? "Full update" : "Incremental update");
  if (!patchLevel.IsEmpty())
  {
    s += ", security patch level ";
    s += patchLevel;
  }
  _comment = s;
  return S_OK;
}

static const Byte k_Signature[] = { 'C', 'r', 'A', 'U', 0, 0, 0, 0, 0, 0, 0, 2 };

REGISTER_ARC_I(
  "AndroidPayload", "bin", NULL, 0xBC,
  k_Signature,
  0,
  0,
  NULL)

}}
