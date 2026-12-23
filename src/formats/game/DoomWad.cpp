// DoomWad.cpp -- 7zfm-qt: .wad files, of two families.
//
//   Doom, Heretic, Hexen, Strife: "IWAD" or "PWAD", the number of lumps,
//   the directory's offset; for each lump its offset, size and name (8
//   bytes). Order means something here: a map is an empty lump with its
//   name (E1M1, MAP01), then its parts under the same names in every map
//   (THINGS, LINEDEFS ...), and sprites, flats and patches are between
//   empty lumps such as S_START and S_END. Both show as folders, so that
//   names don't meet: MAP01/THINGS, S_START/TROOA1.
//
//   Quake (gfx.wad) and Half-Life (textures): "WAD2" and "WAD3", the same
//   header; for each lump its offset, size stored and unpacked, type,
//   compression (never used), and name (16 bytes).
//
// Lumps are stored as they are, and come out as they are: Doom's have no
// extension, as they never say what they are; Quake's get one by type.

#include "Common/ComTry.h"
#include "Common/MyBuffer.h"

#include "7zip/Common/RegisterArc.h"

#include "../common/ItemArchive.h"

#include <string.h>

namespace NArchive {
namespace NDoomWad {

using namespace NItemArc;

static const UInt32 kMaxLumps = (UInt32)1 << 22;

class CHandler Z7_final: public CHandlerBase
{
  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
  void AddDoom(const Byte *dir, UInt32 num);
  void AddQuake(const Byte *dir, UInt32 num);
};

// a map's parts: Doom's, Hexen's, and those of GL nodes (GL_MAP01)
static bool IsMapPart(const AString &name)
{
  static const char * const kParts[] =
  {
    "THINGS", "LINEDEFS", "SIDEDEFS", "VERTEXES", "SEGS", "SSECTORS",
    "NODES", "SECTORS", "REJECT", "BLOCKMAP", "BEHAVIOR", "SCRIPTS",
    "LEAFS", "LIGHTS", "MACROS",
    "GL_VERT", "GL_SEGS", "GL_SSECT", "GL_NODES", "GL_PVS"
  };
  for (const char *p : kParts)
    if (name.IsEqualTo(p))
      return true;
  return false;
}

static bool EndsWith(const AString &s, const char *end)
{
  const unsigned len = MyStringLen(end);
  return s.Len() >= len && strcmp(s.Ptr(s.Len() - len), end) == 0;
}

void CHandler::AddDoom(const Byte *dir, UInt32 num)
{
  enum { kNone, kMap, kUdmf } map = kNone;
  UString mapDir;
  CObjectVector<UString> groups;   // the open X_STARTs
  for (UInt32 i = 0; i < num; i++)
  {
    const Byte *e = dir + (size_t)i * 16;
    const UInt32 size = GetUi32(e + 4);
    AString key;
    key.SetFrom_CalcLen((const char *)e + 8, 8);
    AString next;
    if (i + 1 < num)
      next.SetFrom_CalcLen((const char *)e + 16 + 8, 8);

    CItem item;
    item.Path = NameField(e + 8, 8, false);
    if (item.Path.IsEmpty())
      item.Path = "_";
    item.SetStored(GetUi32(e), size);

    if (map == kMap && !IsMapPart(key))
      map = kNone;
    if (map == kNone)
    {
      // a map's name: whatever comes before its first part. The marker is
      // empty, but some ports keep a script in it
      const bool udmf = next.IsEqualTo("TEXTMAP");
      if (udmf || next.IsEqualTo("THINGS") || next.IsEqualTo("GL_VERT"))
      {
        map = udmf ? kUdmf : kMap;
        mapDir = item.Path;
        mapDir += L'/';
        if (size == 0)
          continue;
      }
      else if (size == 0 && EndsWith(key, "_START"))
      {
        groups.Add(item.Path);
        continue;
      }
      else if (size == 0 && EndsWith(key, "_END") && !groups.IsEmpty())
      {
        groups.DeleteBack();
        continue;
      }
    }
    UString prefix;
    FOR_VECTOR (g, groups)
    {
      prefix += groups[g];
      prefix += L'/';
    }
    if (map != kNone)
      prefix += mapDir;
    if (map == kUdmf && key.IsEqualTo("ENDMAP"))
    {
      map = kNone;
      if (size == 0)
        continue;
    }
    item.Path = prefix + item.Path;
    _items.Add(item);
  }
}

void CHandler::AddQuake(const Byte *dir, UInt32 num)
{
  for (UInt32 i = 0; i < num; i++)
  {
    const Byte *e = dir + (size_t)i * 32;
    CItem item;
    item.Path = NameField(e + 16, 16, false);
    if (item.Path.IsEmpty())
      item.Path = "_";
    switch (e[12])
    {
      case 0x40: item.Path += ".pal"; break;    // palette
      case 0x42: item.Path += ".lmp"; break;    // picture
      case 0x43:                                // Half-Life's texture, with its palette
      case 0x44: item.Path += ".mip"; break;    // Quake's texture
      case 0x46: item.Path += ".fnt"; break;    // font
      default: item.Path += ".lmp"; break;
    }
    item.AddPiece(GetUi32(e), GetUi32(e + 4), GetUi32(e + 8),
        (Byte)(e[13] == 0 ? kMethod_Stored : kMethod_Custom));
    _items.Add(item);
  }
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *)
{
  UInt64 fileSize;
  RINOK(GetStreamSize(stream, fileSize))
  Byte h[12];
  if (fileSize < sizeof(h))
    return S_FALSE;
  RINOK(ReadAt(stream, 0, h, sizeof(h)))
  const bool quake = memcmp(h, "WAD2", 4) == 0 || memcmp(h, "WAD3", 4) == 0;
  if (!quake && memcmp(h, "IWAD", 4) != 0 && memcmp(h, "PWAD", 4) != 0)
    return S_FALSE;
  const UInt32 num = GetUi32(h + 4);
  const UInt32 dirOffset = GetUi32(h + 8);
  const UInt64 dirSize = (UInt64)num * (quake ? 32 : 16);
  if (num > kMaxLumps || dirOffset < sizeof(h) || dirOffset + dirSize > fileSize)
    return S_FALSE;
  CByteBuffer dir((size_t)dirSize);
  RINOK(ReadAt(stream, dirOffset, dir, (size_t)dirSize))
  if (quake)
    AddQuake(dir, num);
  else
    AddDoom(dir, num);

  UInt64 end = dirOffset + dirSize;
  FOR_VECTOR (i, _items)
  {
    const CPiece &p = _items[i].Pieces[0];
    if (p.PackSize != 0 && p.Offset + p.PackSize > end)
      end = p.Offset + p.PackSize;
  }
  if (end > fileSize)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    end = fileSize;
  }
  _phySize = end;
  _comment.Empty();
  for (unsigned i = 0; i < 4; i++)
    _comment += (wchar_t)h[i];
  return S_OK;
}

static const Byte k_Signature[] =
{
  4, 'I', 'W', 'A', 'D',
  4, 'P', 'W', 'A', 'D',
  4, 'W', 'A', 'D', '2',
  4, 'W', 'A', 'D', '3'
};

REGISTER_ARC_I(
  "WAD", "wad", NULL, 0xBB,
  k_Signature,
  0,
  NArcInfoFlags::kMultiSignature,
  NULL)

}}
