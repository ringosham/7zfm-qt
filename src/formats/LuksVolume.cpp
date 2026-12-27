// LuksVolume.cpp -- 7zfm-qt: LUKS encrypted volumes (Linux disk encryption),
// versions 1 and 2. They aren't decrypted: this only says so, instead of
// "cannot open the file as archive".

#include "Common/MyCom.h"

#include "7zip/Common/RegisterArc.h"

#include "common/ItemArchive.h"

#include <string.h>

namespace NArchive {
namespace NLuks {

using namespace NItemArc;

static const Byte k_Signature[] = { 'L', 'U', 'K', 'S', 0xBA, 0xBE };
static const unsigned kHeaderSize = 8;    // the signature and the version

class CHandler Z7_final: public CHandlerBase
{
  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
};

static unsigned Version(const Byte *p)
{
  if (memcmp(p, k_Signature, sizeof(k_Signature)) != 0 || p[6] != 0)
    return 0;
  return p[7] == 1 || p[7] == 2 ? p[7] : 0;
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *)
{
  Byte h[kHeaderSize];
  RINOK(ReadAt(stream, 0, h, kHeaderSize))
  const unsigned version = Version(h);
  if (version == 0)
    return S_FALSE;
  RINOK(GetStreamSize(stream, _phySize))
  _comment = "LUKS version ";
  _comment.Add_UInt32(version);
  _error = "The volume is encrypted. Decryption is not supported";
  return S_OK;
}

API_FUNC_static_IsArc IsArc_Luks(const Byte *p, size_t size)
{
  if (size < kHeaderSize)
    return k_IsArc_Res_NEED_MORE;
  return Version(p) != 0 ? k_IsArc_Res_YES : k_IsArc_Res_NO;
}
}

REGISTER_ARC_I(
  "LUKS", "luks", NULL, 0x9F,
  k_Signature,
  0,
  0,
  IsArc_Luks)

}}
