// DiscGameCube.cpp -- 7zfm-qt: the files on a GameCube disc (.iso, .gcm),
// after nod's types (Luke Street, used under its MIT license, see
// LICENSE.nod):
//
//   a header with the magic C2339F3D at 1C; at 420 where the main program
//   (.dol) and the file system table are; from 440 the disc's boot info,
//   and from 2440 the loader. The table is a list of 12-byte nodes, each a
//   file, or a folder that says where it ends, then the names.
//
// Shown as usual for these discs: the files under "files", and what the
// console starts from under "sys". A Wii disc is encrypted, so not read.

#include "7zip/Common/RegisterArc.h"

#include "../common/ItemArchive.h"

#include <string.h>
#include <vector>

namespace NArchive {
namespace NGameCube {

using namespace NItemArc;

static const Byte k_Signature[] = { 0xC2, 0x33, 0x9F, 0x3D };
static const unsigned kMagicOffset = 0x1C;
static const UInt32 kLoaderOffset = 0x2440;
static const UInt32 kMaxTable = 1 << 26;

class CHandler Z7_final: public CHandlerBase
{
  UInt64 _fileSize;

  void AddFile(const UString &path, UInt64 offset, UInt64 size)
  {
    CItem item;
    item.Path = path;
    item.SetStored(offset, size);
    if (offset + size > _fileSize)
      _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    _items.Add(item);
  }
  void AddDir(const UString &path)
  {
    CItem item;
    item.Path = path;
    item.IsDir = true;
    _items.Add(item);
  }
  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
};

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *)
{
  RINOK(GetStreamSize(stream, _fileSize))
  Byte h[kLoaderOffset + 0x20];
  if (_fileSize < sizeof(h))
    return S_FALSE;
  RINOK(ReadAt(stream, 0, h, sizeof(h)))
  if (memcmp(h + kMagicOffset, k_Signature, sizeof(k_Signature)) != 0)
    return S_FALSE;
  const UInt32 dolOffset = GetBe32(h + 0x420);
  const UInt32 tableOffset = GetBe32(h + 0x424);
  const UInt32 tableSize = GetBe32(h + 0x428);
  if (tableSize < 12 || tableSize > kMaxTable || (UInt64)tableOffset + tableSize > _fileSize)
    return S_FALSE;
  CByteBuffer table(tableSize);
  RINOK(ReadAt(stream, tableOffset, table, tableSize))
  const Byte *t = table;
  const UInt32 num = GetBe32(t + 8);
  if (t[0] != 1 || num == 0 || num > tableSize / 12)
    return S_FALSE;
  const Byte *names = t + (size_t)num * 12;
  const size_t namesSize = tableSize - (size_t)num * 12;

  _phySize = _fileSize;
  AddDir(L"sys");
  AddFile(L"sys/boot.bin", 0, 0x440);
  AddFile(L"sys/bi2.bin", 0x440, 0x2000);
  {
    const UInt64 size = 0x20 + (UInt64)GetBe32(h + kLoaderOffset + 0x14) + GetBe32(h + kLoaderOffset + 0x18);
    if (size <= kMaxTable)
      AddFile(L"sys/apploader.img", kLoaderOffset, size);
  }
  Byte dol[0x100];
  if (dolOffset != 0 && (UInt64)dolOffset + sizeof(dol) <= _fileSize)
  {
    RINOK(ReadAt(stream, dolOffset, dol, sizeof(dol)))
    // 18 sections: their offsets, addresses and sizes
    UInt64 size = sizeof(dol);
    for (unsigned i = 0; i < 18; i++)
      size = MyMax(size, (UInt64)GetBe32(dol + i * 4) + GetBe32(dol + 0x90 + i * 4));
    if (size <= kMaxTable)
      AddFile(L"sys/main.dol", dolOffset, size);
  }
  AddFile(L"sys/fst.bin", tableOffset, tableSize);

  AddDir(L"files");
  struct CFolder { UInt32 End; UString Prefix; };
  std::vector<CFolder> stack;
  stack.push_back({ num, UString(L"files/") });
  for (UInt32 i = 1; i < num; i++)
  {
    while (stack.back().End <= i)
      stack.pop_back();     // the root's end is past them all
    const Byte *p = t + (size_t)i * 12;
    const UInt32 nameOffset = GetBe32(p) & 0xFFFFFF;
    const UInt32 end = GetBe32(p + 8);
    if (nameOffset >= namesSize || p[0] > 1)
    {
      _errorFlags |= kpv_ErrorFlags_HeadersError;
      break;
    }
    AString name;
    name.SetFrom_CalcLen((const char *)names + nameOffset, (unsigned)MyMin(namesSize - nameOffset, (size_t)1024));
    UString path = stack.back().Prefix;
    {
      UString n = FromCodePage(name, 932);
      n.Replace(L'/', L'_');
      if (n.IsEmpty())
        n = L"_";
      path += n;
    }
    if (p[0] == 0)
    {
      AddFile(path, GetBe32(p + 4), end);
      continue;
    }
    if (end <= i || end > stack.back().End || path.Len() > (1 << 13))
    {
      _errorFlags |= kpv_ErrorFlags_HeadersError;
      break;
    }
    AddDir(path);
    path += L'/';
    stack.push_back({ end, path });
  }

  {
    // "GAME01 Title"
    AString id, title;
    id.SetFrom_CalcLen((const char *)h, 6);
    title.SetFrom_CalcLen((const char *)h + 0x20, 0x40);
    _comment = FromCodePage(id, 932);
    _comment += L' ';
    _comment += FromCodePage(title, 932);
  }
  return S_OK;
}

REGISTER_ARC_I("GameCube", "iso gcm", NULL, 0x9A, k_Signature, kMagicOffset, 0, NULL)

}}
