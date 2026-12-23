// ValveVpk.cpp -- 7zfm-qt: Valve's Source engine packs (.vpk), after
// ValvePak (Pavel Djundik, MIT license; ValvePak/Package.Read.cs):
//
//   0x55AA1234, version (1 or 2), the size of the directory tree; from
//   version 2 the sizes of four sections after the tree: file data, MD5s of
//   the archives, other MD5s, signature. The tree is three nested lists of
//   NUL-terminated strings, each list ended by an empty one: extension,
//   folder, name (" " for none). After a name: CRC-32, preload size (16
//   bits), archive index (16), offset, length, 0xFFFF, and the preload
//   bytes, which come before the rest of the file's data.
//
// Archive index 0x7FFF is the file data after the tree; any other is a
// file beside this one: pak01_dir.vpk goes with pak01_000.vpk and so on.
// Titanfall's and Apex Legends' packs (version 0x30002) are another format.

#include "Common/ComTry.h"
#include "Common/MyBuffer.h"
#include "Common/IntToString.h"

#include "7zip/Common/RegisterArc.h"

#include "../common/ItemArchive.h"

#include <string.h>

namespace NArchive {
namespace NVpk {

using namespace NItemArc;

static const UInt32 kMagic = 0x55AA1234;
static const UInt32 kDirArchive = 0x7FFF;
static const unsigned kEntrySize = 4 + 2 + 2 + 4 + 4 + 2;

class CHandler Z7_final: public CHandlerBase
{
  UString _base, _ext;                 // of the archives beside this one
  CRecordVector<UInt32> _archives;     // the index of each of _extraStreams
  CRecordVector<UInt64> _archiveSizes;

  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
  void Close2() Z7_override { _archives.Clear(); _archiveSizes.Clear(); }
  HRESULT GetArchive(IArchiveOpenCallback *callback, UInt32 index, unsigned &slot);
};

// (slot): of the archive in _extraStreams, with no stream if it's missing
HRESULT CHandler::GetArchive(IArchiveOpenCallback *callback, UInt32 index, unsigned &slot)
{
  // files of one archive tend to come together
  for (unsigned i = _archives.Size(); i != 0;)
    if (_archives[--i] == index)
    {
      slot = i;
      return S_OK;
    }
  char num[16];
  // at least three digits
  ConvertUInt32ToString(index, num);
  UString name = _base;
  for (unsigned len = MyStringLen(num); len < 3; len++)
    name += L'0';
  name += num;
  name += _ext;
  CMyComPtr<IInStream> s;
  RINOK(OpenSiblingFile(callback, name, s))
  UInt64 size = 0;
  if (s)
    RINOK(GetStreamSize(s, size))
  slot = _archives.Size();
  _archives.Add(index);
  _archiveSizes.Add(size);
  _extraStreams.Add(s);
  return S_OK;
}

// the next string of the tree, (len) without its NUL; false at a cut tree
static bool NextString(const Byte *tree, size_t size, size_t &pos, const Byte *&s, size_t &len)
{
  if (pos >= size)
    return false;
  s = tree + pos;
  const Byte *end = (const Byte *)memchr(s, 0, size - pos);
  if (!end)
    return false;
  len = (size_t)(end - s);
  pos += len + 1;
  return true;
}

static bool IsNone(const Byte *s, size_t len) { return len == 1 && s[0] == ' '; }

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *callback)
{
  UInt64 fileSize;
  RINOK(GetStreamSize(stream, fileSize))
  Byte h[28];
  if (fileSize < 12)
    return S_FALSE;
  RINOK(ReadAt(stream, 0, h, 12))
  if (GetUi32(h) != kMagic)
    return S_FALSE;
  const UInt32 version = GetUi32(h + 4);
  const UInt32 treeSize = GetUi32(h + 8);
  if (version != 1 && version != 2)
    return S_FALSE;
  UInt32 headerSize = 12;
  UInt64 sections = 0;
  if (version == 2)
  {
    headerSize = 28;
    if (fileSize < headerSize)
      return S_FALSE;
    RINOK(ReadAt(stream, 12, h + 12, 16))
    for (unsigned i = 12; i < 28; i += 4)
      sections += GetUi32(h + i);
  }
  if (treeSize > fileSize - headerSize)
    return S_FALSE;
  CByteBuffer tree(treeSize);
  RINOK(ReadAt(stream, headerSize, tree, treeSize))

  // "pak01_dir.vpk": pak01_000.vpk; "name.vpk": name_000.vpk
  _base = GetArcName(callback);
  _ext.Empty();
  const int dot = _base.ReverseFind_Dot();
  if (dot >= 0)
  {
    _ext = _base.Ptr((unsigned)dot);
    _base.DeleteFrom((unsigned)dot);
  }
  if (_base.Len() > 4 && StringsAreEqualNoCase_Ascii(_base.RightPtr(4), "_dir"))
    _base.DeleteFrom(_base.Len() - 4);
  _base += L'_';

  const UInt64 dataStart = (UInt64)headerSize + treeSize;
  UInt64 end = dataStart + sections;
  size_t pos = 0;
  const Byte *ext, *dir, *name;
  size_t extLen, dirLen, nameLen;
  for (;;)
  {
    if (!NextString(tree, treeSize, pos, ext, extLen))
      return S_FALSE;
    if (extLen == 0)
      break;
    for (;;)
    {
      if (!NextString(tree, treeSize, pos, dir, dirLen))
        return S_FALSE;
      if (dirLen == 0)
        break;
      UString prefix;
      if (!IsNone(dir, dirLen))
      {
        prefix = NameField(dir, dirLen, true);
        prefix += L'/';
      }
      for (;;)
      {
        if (!NextString(tree, treeSize, pos, name, nameLen))
          return S_FALSE;
        if (nameLen == 0)
          break;
        if (treeSize - pos < kEntrySize)
          return S_FALSE;
        const Byte *e = tree + pos;
        pos += kEntrySize;
        const UInt32 preload = GetUi16(e + 4);
        const UInt32 archive = GetUi16(e + 6);
        const UInt32 offset = GetUi32(e + 8);
        const UInt32 length = GetUi32(e + 12);
        if (GetUi16(e + 16) != 0xFFFF || preload > treeSize - pos)
          return S_FALSE;

        CItem item;
        item.Path = prefix;
        if (!IsNone(name, nameLen))
          item.Path += NameField(name, nameLen, false);
        if (!IsNone(ext, extLen))
        {
          item.Path += L'.';
          item.Path += NameField(ext, extLen, false);
        }
        item.CheckType = kCheck_Crc32;
        item.Check = GetUi32(e);
        if (preload != 0)
          item.AddPiece(headerSize + pos, preload, preload, kMethod_Stored);
        pos += preload;
        if (length != 0)
        {
          if (archive == kDirArchive)
          {
            const UInt64 start = dataStart + offset;
            item.AddPiece(start, length, length, kMethod_Stored);
            if (start + length > end)
              end = start + length;
          }
          else
          {
            unsigned slot;
            RINOK(GetArchive(callback, archive, slot))
            item.AddPiece(offset, length, length, kMethod_Stored, 0, slot + 1);
            if (_extraStreams[slot] && (UInt64)offset + length > _archiveSizes[slot])
              _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
          }
        }
        else if (preload == 0)
          item.SetStored(dataStart, 0);
        _items.Add(item);
      }
    }
  }
  if (end > fileSize)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    end = fileSize;
  }
  _phySize = end;
  _comment = (version == 1) ? "VPK 1" : "VPK 2";
  return S_OK;
}

static const Byte k_Signature[] = { 0x34, 0x12, 0xAA, 0x55 };

REGISTER_ARC_I(
  "VPK", "vpk", NULL, 0xB9,
  k_Signature,
  0,
  0,
  NULL)

}}
