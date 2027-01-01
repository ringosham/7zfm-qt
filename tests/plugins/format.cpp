// format.cpp -- in the 7-Zip library for the tests: "PlugTest", files of
// "PLUGTEST" and then the one item's data.

#include "Common/ComTry.h"
#include "Common/MyBuffer.h"
#include "Windows/PropVariant.h"
#include "7zip/Common/ProgressUtils.h"
#include "7zip/Common/RegisterArc.h"
#include "7zip/Common/StreamUtils.h"
#include "7zip/Common/StreamObjects.h"
#include "7zip/PropID.h"

namespace NArchive {
namespace NPlugTest {

static const Byte k_Signature[] = { 'P', 'L', 'U', 'G', 'T', 'E', 'S', 'T' };

Z7_CLASS_IMP_CHandler_IInArchive_0
  CByteBuffer _data;
};

static const Byte kProps[] = { kpidPath, kpidSize };
IMP_IInArchive_Props
IMP_IInArchive_ArcProps_NO_Table

Z7_COM7F_IMF(CHandler::GetArchiveProperty(PROPID, PROPVARIANT *value))
{
  NWindows::NCOM::CPropVariant prop;
  prop.Detach(value);
  return S_OK;
}

Z7_COM7F_IMF(CHandler::GetNumberOfItems(UInt32 *numItems)) { *numItems = 1; return S_OK; }

Z7_COM7F_IMF(CHandler::GetProperty(UInt32, PROPID propID, PROPVARIANT *value))
{
  NWindows::NCOM::CPropVariant prop;
  if (propID == kpidPath)
    prop = "plugged.txt";
  else if (propID == kpidSize)
    prop = (UInt64)_data.Size();
  prop.Detach(value);
  return S_OK;
}

Z7_COM7F_IMF(CHandler::Open(IInStream *stream, const UInt64 *, IArchiveOpenCallback *))
{
  COM_TRY_BEGIN
  UInt64 size;
  RINOK(InStream_GetSize_SeekToBegin(stream, size))
  Byte head[sizeof(k_Signature)];
  if (size < sizeof(head) || size > (1 << 20))
    return S_FALSE;
  RINOK(ReadStream_FALSE(stream, head, sizeof(head)))
  if (memcmp(head, k_Signature, sizeof(head)) != 0)
    return S_FALSE;
  _data.Alloc((size_t)size - sizeof(head));
  return ReadStream_FALSE(stream, _data, _data.Size());
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::Close()) { _data.Free(); return S_OK; }

Z7_COM7F_IMF(CHandler::Extract(const UInt32 *, UInt32 numItems, Int32 testMode, IArchiveExtractCallback *callback))
{
  COM_TRY_BEGIN
  if (numItems == 0)
    return S_OK;
  RINOK(callback->SetTotal(_data.Size()))
  CMyComPtr<ISequentialOutStream> out;
  const Int32 mode = testMode ? NExtract::NAskMode::kTest : NExtract::NAskMode::kExtract;
  RINOK(callback->GetStream(0, &out, mode))
  RINOK(callback->PrepareOperation(mode))
  if (out)
    RINOK(WriteStream(out, _data, _data.Size()))
  out.Release();
  return callback->SetOperationResult(NExtract::NOperationResult::kOK);
  COM_TRY_END
}

REGISTER_ARC_I("PlugTest", "plug", NULL, 0xEE, k_Signature, 0, 0, NULL)

}}
