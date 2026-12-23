// QuakePak.cpp -- 7zfm-qt: Quake's .pak, which Quake II, Half-Life and
// other games on those engines use too, and SiN's .sin with longer names:
//
//   "PACK" (SiN: "SPAK"), the directory's offset and size; the directory:
//   for each file its name (56 bytes, SiN 120, with '/'), offset and size.
//   The files are stored as they are.
//
// Unreal's .pak is another format (UnrealPak.cpp), known by its end.

#include "Common/ComTry.h"
#include "Common/MyBuffer.h"

#include "7zip/Common/RegisterArc.h"

#include "../common/ItemArchive.h"

#include <string.h>

namespace NArchive {
namespace NQuakePak {

using namespace NItemArc;

static const UInt32 kMaxDirSize = (UInt32)1 << 28;

class CHandler Z7_final: public CHandlerBase
{
  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
};

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *)
{
  UInt64 fileSize;
  RINOK(GetStreamSize(stream, fileSize))
  Byte h[12];
  if (fileSize < sizeof(h))
    return S_FALSE;
  RINOK(ReadAt(stream, 0, h, sizeof(h)))
  const bool sin = memcmp(h, "SPAK", 4) == 0;
  if (!sin && memcmp(h, "PACK", 4) != 0)
    return S_FALSE;
  const unsigned nameSize = sin ? 120 : 56;
  const unsigned entrySize = nameSize + 8;
  const UInt32 dirOffset = GetUi32(h + 4);
  const UInt32 dirSize = GetUi32(h + 8);
  if (dirOffset < sizeof(h) || dirSize % entrySize != 0 || dirSize > kMaxDirSize
      || (UInt64)dirOffset + dirSize > fileSize)
    return S_FALSE;
  CByteBuffer dir(dirSize);
  RINOK(ReadAt(stream, dirOffset, dir, dirSize))
  UInt64 end = (UInt64)dirOffset + dirSize;
  for (UInt32 pos = 0; pos < dirSize; pos += entrySize)
  {
    const Byte *e = dir + pos;
    const UInt32 offset = GetUi32(e + nameSize);
    const UInt32 size = GetUi32(e + nameSize + 4);
    CItem item;
    item.Path = NameField(e, nameSize, true);
    if (item.Path.IsEmpty())
      return S_FALSE;
    item.SetStored(offset, size);
    if ((UInt64)offset + size > end)
      end = (UInt64)offset + size;
    _items.Add(item);
  }
  if (end > fileSize)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    end = fileSize;
  }
  _phySize = end;
  if (sin)
    _comment = "SiN";
  return S_OK;
}

static const Byte k_Signature[] = { 4, 'P', 'A', 'C', 'K', 4, 'S', 'P', 'A', 'K' };

REGISTER_ARC_I(
  "QuakePak", "pak sin", NULL, 0xBA,
  k_Signature,
  0,
  NArcInfoFlags::kMultiSignature,
  NULL)

}}
