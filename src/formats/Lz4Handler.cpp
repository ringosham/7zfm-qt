// Lz4Handler.cpp -- 7zfm-qt: LZ4 (.lz4, .tar.lz4, .tlz4), which upstream
// doesn't read. After lz4's doc/lz4_Frame_format.md: any number of frames,
// one after another, whose data belongs together:
//
//   LZ4 frame   0x184D2204, a descriptor (flags, block size, optional
//               content size and dictionary ID, a checksum byte), blocks of
//               a 32-bit size (top bit: stored) and data, an optional
//               XXH32 after each, a zero size, an optional XXH32 of it all
//   legacy      0x184C2102, blocks of a 32-bit size and data that unpack to
//               8 MiB each but the last (lz4 -l, Linux kernel images)
//   skippable   0x184D2A50 to 5F, a 32-bit size, and that many bytes
//
// Like upstream's gzip and xz handlers: one item, named after the archive
// (".tlz4" becomes ".tar"), read sequentially. Decoding is liblz4's.
// Open() walks the block sizes, for the packed size and a cut file; the
// unpacked size is known only when every frame stores it (lz4
// --content-size).

#include "Common/ComTry.h"
#include "Common/MyBuffer.h"
#include "Common/MyCom.h"
#include "Common/MyString.h"

#include "Windows/PropVariant.h"

#include "7zip/Archive/IArchive.h"
#include "7zip/Common/ProgressUtils.h"
#include "7zip/Common/RegisterArc.h"
#include "7zip/Common/StreamUtils.h"
#include "7zip/PropID.h"

#include "common/ItemArchive.h"

#include <lz4.h>
#include <lz4frame.h>

#include <string.h>

using namespace NWindows;

namespace NArchive {
namespace NLz4 {

using NItemArc::GetUi32;
using NItemArc::ReadAt;

static const UInt32 kMagic_Frame = 0x184D2204;
static const UInt32 kMagic_Legacy = 0x184C2102;
static const UInt32 kMagic_Skippable = 0x184D2A50;   // to ...5F

static const UInt32 kLegacyBlockSize = (UInt32)8 << 20;
static const unsigned kHeaderMax = 19;               // LZ4F_HEADER_SIZE_MAX
// Open() gives up counting there: 128 GiB of lz4's default 4 MiB blocks
static const UInt32 kMaxBlocksToWalk = 1 << 15;

static bool IsSkippable(UInt32 magic) { return (magic & 0xFFFFFFF0) == kMagic_Skippable; }
static bool IsMagic(UInt32 magic) { return magic == kMagic_Frame || magic == kMagic_Legacy || IsSkippable(magic); }

struct CFrameHeader
{
  UInt32 Size;            // of the header
  UInt32 BlockSize;
  bool BlockChecksum;
  bool ContentChecksum;
  bool ContentSize_Defined;
  bool Dictionary;
  UInt64 ContentSize;

  // (size): the bytes at (p). false: not a frame header
  bool Parse(const Byte *p, size_t size);
};

bool CFrameHeader::Parse(const Byte *p, size_t size)
{
  if (size < 7 || GetUi32(p) != kMagic_Frame)
    return false;
  LZ4F_dctx *ctx = NULL;
  if (LZ4F_isError(LZ4F_createDecompressionContext(&ctx, LZ4F_VERSION)))
    return false;
  LZ4F_frameInfo_t info;
  memset(&info, 0, sizeof(info));
  size_t n = size;
  // checks the version, the reserved bits and the header's checksum
  const size_t r = LZ4F_getFrameInfo(ctx, &info, p, &n);
  LZ4F_freeDecompressionContext(ctx);
  if (LZ4F_isError(r))
    return false;
  const Byte flags = p[4];
  Size = (UInt32)n;
  BlockSize = (UInt32)1 << (8 + 2 * ((p[5] >> 4) & 7));
  BlockChecksum = (flags & 0x10) != 0;
  ContentSize_Defined = (flags & 0x08) != 0;
  ContentChecksum = (flags & 0x04) != 0;
  Dictionary = (flags & 0x01) != 0;
  ContentSize = info.contentSize;
  return true;
}

Z7_CLASS_IMP_CHandler_IInArchive_0

  CMyComPtr<IInStream> _stream;
  UInt64 _phySize;
  UInt64 _unpackSize;
  UInt32 _numFrames;
  UInt32 _blockSize;        // of the first frame
  bool _legacy;
  bool _phySize_Defined;
  bool _unpackSize_Defined;
  bool _truncated;

  HRESULT Walk(IInStream *stream, UInt64 fileSize);
  void MethodString(NCOM::CPropVariant &prop) const;
};

static const Byte kProps[] =
{
  kpidSize,
  kpidPackSize,
  kpidMethod
};

static const Byte kArcProps[] =
{
  kpidNumStreams,
  kpidMethod
};

IMP_IInArchive_Props
IMP_IInArchive_ArcProps

void CHandler::MethodString(NCOM::CPropVariant &prop) const
{
  AString s ("LZ4:");
  if (_blockSize >= (1 << 20))
  {
    s.Add_UInt32(_blockSize >> 20);
    s += "m";
  }
  else
  {
    s.Add_UInt32(_blockSize >> 10);
    s += "k";
  }
  if (_legacy)
    s += " Legacy";
  prop = s;
}

Z7_COM7F_IMF(CHandler::GetArchiveProperty(PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NCOM::CPropVariant prop;
  switch (propID)
  {
    case kpidPhySize: if (_phySize_Defined) prop = _phySize; break;
    case kpidNumStreams: if (_phySize_Defined) prop = _numFrames; break;
    case kpidMethod: MethodString(prop); break;
    case kpidErrorFlags: if (_truncated) prop = (UInt32)kpv_ErrorFlags_UnexpectedEnd; break;
    default: break;
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::GetNumberOfItems(UInt32 *numItems))
{
  *numItems = 1;
  return S_OK;
}

Z7_COM7F_IMF(CHandler::GetProperty(UInt32, PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NCOM::CPropVariant prop;
  switch (propID)
  {
    case kpidSize: if (_unpackSize_Defined) prop = _unpackSize; break;
    case kpidPackSize: if (_phySize_Defined) prop = _phySize; break;
    case kpidMethod: MethodString(prop); break;
    default: break;
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}

// the frames from the start, by their block sizes
HRESULT CHandler::Walk(IInStream *stream, UInt64 fileSize)
{
  UInt64 pos = 0, unpack = 0;
  UInt32 blocks = 0;
  bool sizesDefined = true;
  while (fileSize - pos >= 4)
  {
    Byte h[kHeaderMax];
    memset(h, 0, sizeof(h));
    const size_t hSize = (size_t)MyMin(fileSize - pos, (UInt64)sizeof(h));
    RINOK(ReadAt(stream, pos, h, hSize))
    const UInt32 magic = GetUi32(h);
    if (IsSkippable(magic))
    {
      if (hSize < 8 || GetUi32(h + 4) > fileSize - pos - 8)
      {
        _truncated = true;
        return S_OK;
      }
      pos += 8 + (UInt64)GetUi32(h + 4);
      if (++blocks > kMaxBlocksToWalk)
        return S_OK;
      continue;
    }
    const bool legacy = (magic == kMagic_Legacy);
    CFrameHeader fh;
    if (!legacy && !fh.Parse(h, hSize))
      break;   // other data after the last frame
    if (_numFrames++ == 0)
    {
      _legacy = legacy;
      _blockSize = legacy ? kLegacyBlockSize : fh.BlockSize;
    }
    if (!legacy && fh.ContentSize_Defined)
      unpack += fh.ContentSize;
    else
      sizesDefined = false;
    pos += legacy ? 4 : fh.Size;
    const UInt32 blockLimit = legacy ? (UInt32)LZ4_COMPRESSBOUND(kLegacyBlockSize) : fh.BlockSize;
    for (;;)
    {
      if (++blocks > kMaxBlocksToWalk)
        return S_OK;
      Byte b[4];
      if (fileSize - pos < 4)
      {
        // a legacy frame has no end mark
        if (legacy && fileSize == pos)
          break;
        _truncated = true;
        return S_OK;
      }
      RINOK(ReadAt(stream, pos, b, 4))
      const UInt32 v = GetUi32(b);
      if (legacy)
      {
        if (IsMagic(v))
          break;
        if (v > blockLimit)
        {
          if (fileSize - pos == 4)
            pos += 4;    // a kernel image: its unpacked size
          break;
        }
      }
      else if (v == 0)
      {
        pos += 4 + (fh.ContentChecksum ? 4 : 0);
        if (pos > fileSize)
        {
          _truncated = true;
          return S_OK;
        }
        break;
      }
      const UInt32 size = legacy ? v : (v & 0x7FFFFFFF);
      if (size > blockLimit)
        return S_OK;     // damaged; decoding says so
      const UInt64 next = pos + 4 + size + (!legacy && fh.BlockChecksum ? 4 : 0);
      if (next > fileSize)
      {
        _truncated = true;
        return S_OK;
      }
      pos = next;
    }
  }
  if (_numFrames == 0)
    return S_OK;
  _phySize = pos;
  _phySize_Defined = true;
  _unpackSize = unpack;
  _unpackSize_Defined = sizesDefined;
  return S_OK;
}

Z7_COM7F_IMF(CHandler::Open(IInStream *stream, const UInt64 *, IArchiveOpenCallback *))
{
  COM_TRY_BEGIN
  Close();
  UInt64 fileSize;
  RINOK(NItemArc::GetStreamSize(stream, fileSize))
  RINOK(Walk(stream, fileSize))
  if (_numFrames == 0)
    return S_FALSE;
  _stream = stream;
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::Close())
{
  _stream.Release();
  _phySize = 0;
  _unpackSize = 0;
  _numFrames = 0;
  _blockSize = 0;
  _legacy = false;
  _phySize_Defined = false;
  _unpackSize_Defined = false;
  _truncated = false;
  return S_OK;
}

// ---------- decoding ----------

struct CLz4fContext
{
  LZ4F_dctx *Ctx;
  CLz4fContext(): Ctx(NULL) {}
  ~CLz4fContext() { if (Ctx) LZ4F_freeDecompressionContext(Ctx); }
};

class CDecoder
{
  ISequentialInStream *_in;
  ISequentialOutStream *_out;
  ICompressProgressInfo *_progress;
  CByteBuffer _buf;
  size_t _pos, _lim;
  bool _eof;
  UInt64 _inTotal, _outTotal;

  static const size_t kBufSize = (size_t)1 << 20;

  size_t Avail() const { return _lim - _pos; }
  const Byte *Cur() const { return (const Byte *)_buf + _pos; }
  void Skip(size_t n) { _pos += n; _inTotal += n; }

  // keeps at least (need) bytes in the buffer unless the input ends
  HRESULT Fill(size_t need)
  {
    if (Avail() >= need || _eof)
      return S_OK;
    if (need > _buf.Size())
      _buf.ChangeSize_KeepData(need, _lim);
    memmove(_buf, _buf + _pos, Avail());
    _lim -= _pos;
    _pos = 0;
    while (_lim < need && !_eof)
    {
      size_t n = _buf.Size() - _lim;
      RINOK(ReadStream(_in, _buf + _lim, &n))
      if (n == 0)
        _eof = true;
      _lim += n;
    }
    return S_OK;
  }

  HRESULT Write(const Byte *data, size_t size)
  {
    if (_out && size != 0)
      RINOK(WriteStream(_out, data, size))
    _outTotal += size;
    return _progress ? _progress->SetRatioInfo(&_inTotal, &_outTotal) : S_OK;
  }

  HRESULT Frame(Int32 &opRes);
  HRESULT Legacy(Int32 &opRes);
  HRESULT Skippable(Int32 &opRes);
public:
  CDecoder(ISequentialInStream *in, ISequentialOutStream *out, ICompressProgressInfo *progress):
      _in(in), _out(out), _progress(progress), _buf(kBufSize),
      _pos(0), _lim(0), _eof(false), _inTotal(0), _outTotal(0) {}
  HRESULT Code(Int32 &opRes);
};

HRESULT CDecoder::Frame(Int32 &opRes)
{
  RINOK(Fill(kHeaderMax))
  CFrameHeader fh;
  if (!fh.Parse(Cur(), Avail()))
  {
    opRes = NExtract::NOperationResult::kDataError;
    return S_OK;
  }
  if (fh.Dictionary)
  {
    opRes = NExtract::NOperationResult::kUnsupportedMethod;
    return S_OK;
  }
  CLz4fContext c;
  if (LZ4F_isError(LZ4F_createDecompressionContext(&c.Ctx, LZ4F_VERSION)))
    return E_OUTOFMEMORY;
  CByteBuffer out(fh.BlockSize);
  for (;;)
  {
    RINOK(Fill(1))
    size_t inLen = Avail(), outLen = out.Size();
    const size_t r = LZ4F_decompress(c.Ctx, out, &outLen, Cur(), &inLen, NULL);
    if (LZ4F_isError(r))
    {
      // "ERROR_contentChecksum_invalid", "ERROR_blockChecksum_invalid"
      opRes = strstr(LZ4F_getErrorName(r), "Checksum") ?
          NExtract::NOperationResult::kCRCError :
          NExtract::NOperationResult::kDataError;
      return S_OK;
    }
    Skip(inLen);
    RINOK(Write(out, outLen))
    if (r == 0)
      return S_OK;
    if (inLen == 0 && outLen == 0)
    {
      opRes = (_eof && Avail() == 0) ?
          NExtract::NOperationResult::kUnexpectedEnd :
          NExtract::NOperationResult::kDataError;
      return S_OK;
    }
  }
}

HRESULT CDecoder::Legacy(Int32 &opRes)
{
  Skip(4);
  CByteBuffer out(kLegacyBlockSize);
  for (;;)
  {
    RINOK(Fill(4))
    if (Avail() == 0)
      return S_OK;
    if (Avail() < 4)
    {
      opRes = NExtract::NOperationResult::kUnexpectedEnd;
      return S_OK;
    }
    const UInt32 size = GetUi32(Cur());
    if (IsMagic(size))
      return S_OK;
    if (size > (UInt32)LZ4_COMPRESSBOUND(kLegacyBlockSize))
    {
      // a Linux kernel image ends with its unpacked size
      RINOK(Fill(5))
      if (Avail() == 4)
        Skip(4);
      return S_OK;
    }
    RINOK(Fill(4 + (size_t)size))
    if (Avail() < 4 + (size_t)size)
    {
      opRes = NExtract::NOperationResult::kUnexpectedEnd;
      return S_OK;
    }
    const int n = LZ4_decompress_safe((const char *)Cur() + 4, (char *)(Byte *)out, (int)size, (int)kLegacyBlockSize);
    if (n < 0)
    {
      opRes = NExtract::NOperationResult::kDataError;
      return S_OK;
    }
    Skip(4 + (size_t)size);
    RINOK(Write(out, (size_t)n))
  }
}

HRESULT CDecoder::Skippable(Int32 &opRes)
{
  RINOK(Fill(8))
  if (Avail() < 8)
  {
    opRes = NExtract::NOperationResult::kUnexpectedEnd;
    return S_OK;
  }
  UInt64 rem = GetUi32(Cur() + 4);
  Skip(8);
  while (rem != 0)
  {
    RINOK(Fill(1))
    if (Avail() == 0)
    {
      opRes = NExtract::NOperationResult::kUnexpectedEnd;
      return S_OK;
    }
    const size_t n = (size_t)MyMin(rem, (UInt64)Avail());
    Skip(n);
    rem -= n;
  }
  return S_OK;
}

HRESULT CDecoder::Code(Int32 &opRes)
{
  opRes = NExtract::NOperationResult::kOK;
  for (bool first = true; opRes == NExtract::NOperationResult::kOK; first = false)
  {
    RINOK(Fill(4))
    if (Avail() == 0 && !first)
      break;
    const UInt32 magic = Avail() >= 4 ? GetUi32(Cur()) : 0;
    if (magic == kMagic_Frame)
    {
      RINOK(Frame(opRes))
    }
    else if (magic == kMagic_Legacy)
    {
      RINOK(Legacy(opRes))
    }
    else if (IsSkippable(magic))
    {
      RINOK(Skippable(opRes))
    }
    else
      opRes = first ?
          NExtract::NOperationResult::kDataError :
          NExtract::NOperationResult::kDataAfterEnd;
  }
  return S_OK;
}

Z7_COM7F_IMF(CHandler::Extract(const UInt32 *indices, UInt32 numItems,
    Int32 testMode, IArchiveExtractCallback *extractCallback))
{
  COM_TRY_BEGIN
  if (numItems == 0)
    return S_OK;
  if (numItems != (UInt32)(Int32)-1 && (numItems != 1 || indices[0] != 0))
    return E_INVALIDARG;
  if (_phySize_Defined)
    RINOK(extractCallback->SetTotal(_phySize))
  CMyComPtr<ISequentialOutStream> outStream;
  const Int32 askMode = testMode ?
      NExtract::NAskMode::kTest :
      NExtract::NAskMode::kExtract;
  RINOK(extractCallback->GetStream(0, &outStream, askMode))
  if (!testMode && !outStream)
    return S_OK;
  RINOK(extractCallback->PrepareOperation(askMode))
  CMyComPtr2_Create<ICompressProgressInfo, CLocalProgress> lps;
  lps->Init(extractCallback, true);
  RINOK(InStream_SeekToBegin(_stream))
  Int32 opRes;
  {
    CDecoder decoder(_stream, outStream, lps);
    RINOK(decoder.Code(opRes))
  }
  outStream.Release();
  return extractCallback->SetOperationResult(opRes);
  COM_TRY_END
}

static const Byte k_Signature[] =
{
  4, 0x04, 0x22, 0x4D, 0x18,
  4, 0x02, 0x21, 0x4C, 0x18
};

REGISTER_ARC_I(
  "lz4", "lz4 tlz4", "* .tar", 0xB7,
  k_Signature,
  0,
  NArcInfoFlags::kKeepName | NArcInfoFlags::kMultiSignature,
  NULL)

}}
