// AsarHandler.cpp -- 7zfm-qt: Electron's application archives (.asar), after
// electron/asar (MIT license; src/disk.ts, src/filesystem.ts):
//
//   Chromium "pickles": 4, then the size of the header pickle; the header
//   pickle: its payload's size, the JSON's length, the JSON (UTF-8), padded
//   to 4 bytes. The files' data follows, one after another.
//
//   {"files": {"dir": {"files": {...}},
//              "a.js": {"size": 12, "offset": "0", "executable": true,
//                       "integrity": {"algorithm": "SHA256", "hash": ...}},
//              "x.node": {"size": 34, "unpacked": true},
//              "l": {"link": "dir/target"}}}
//
// Offsets are strings (they may pass 2^53) and count from the data's start.
// Files marked "unpacked" (native modules, mostly) are beside the archive,
// in <name>.asar.unpacked/. They are often signed after packing, so they
// have the size they have on disk, and their hash isn't checked. Links are
// stored relative to the root; here they are relative to their own folder,
// as a symbolic link is.

#include "Common/ComTry.h"
#include "Common/MyBuffer.h"
#include "Common/MyLinux.h"

#include "7zip/Common/RegisterArc.h"

#include "common/ItemArchive.h"
#include "../core/QtConv.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

namespace NArchive {
namespace NAsar {

using namespace NItemArc;

static const UInt32 kMaxHeader = (UInt32)1 << 29;
static const unsigned kPrefixSize = 16;
// files beside the archive are all opened with it: not more than this many
static const unsigned kMaxUnpacked = 200;

class CHandler Z7_final: public CHandlerBase
{
  UInt64 _dataStart;
  UInt64 _fileSize;
  UInt64 _end;
  UString _unpackedDir;
  IArchiveOpenCallback *_callback;   // while Open2 runs

  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
  HRESULT AddFolder(const QJsonObject &files, const UString &prefix);
  HRESULT AddUnpacked(CItem &item);
};

static bool ParseHash(const QString &s, CByteBuffer &hash)
{
  const QByteArray b = QByteArray::fromHex(s.toLatin1());
  if (b.size() != 32 || s.size() != 64)
    return false;
  hash.CopyFrom((const Byte *)b.constData(), 32);
  return true;
}

// (link), from the archive's root, as seen from the folder of (path)
static UString RelativeLink(const UString &path, UString link)
{
  link.Replace(L'\\', L'/');
  UString p = path;
  // the folders both have in common
  for (;;)
  {
    const int a = p.Find(L'/'), b = link.Find(L'/');
    if (a < 0 || a != b || p.Left((unsigned)a) != link.Left((unsigned)b))
      break;
    p.DeleteFrontal((unsigned)a + 1);
    link.DeleteFrontal((unsigned)b + 1);
  }
  UString res;
  for (unsigned i = 0; i < p.Len(); i++)
    if (p[i] == '/')
      res += "../";
  res += link;
  return res;
}

HRESULT CHandler::AddUnpacked(CItem &item)
{
  item.Method = "Unpacked";
  CMyComPtr<IInStream> s;
  if (_extraStreams.Size() < kMaxUnpacked)
    RINOK(OpenSiblingFile(_callback, _unpackedDir + item.Path, s))
  if (s)
  {
    UInt64 size = 0;
    RINOK(GetStreamSize(s, size))
    item.Size = 0;
    _extraStreams.Add(s);
    item.AddPiece(0, size, size, kMethod_Stored, 0, _extraStreams.Size());
  }
  else if (item.Size != 0)
  {
    // the size the index gives, without data: "Unavailable data"
    const UInt64 size = item.Size;
    item.Size = 0;
    item.AddPiece(0, size, size, kMethod_Stored, 0, (UInt32)(Int32)-1);
  }
  item.PackSize = 0;
  return S_OK;
}

HRESULT CHandler::AddFolder(const QJsonObject &files, const UString &prefix)
{
  for (QJsonObject::const_iterator it = files.begin(); it != files.end(); ++it)
  {
    const QString name = it.key();
    if (!it.value().isObject() || name.isEmpty() || name.contains(QLatin1Char('/')))
      return S_FALSE;
    const QJsonObject o = it.value().toObject();
    CItem item;
    item.Path = prefix + ToU(name);

    const QJsonValue sub = o.value(QLatin1String("files"));
    if (sub.isObject())
    {
      item.IsDir = true;
      const UString path = item.Path;
      _items.Add(item);
      // QJsonDocument has a limit of its own for the depth (1024)
      RINOK(AddFolder(sub.toObject(), path + L'/'))
      continue;
    }

    const QJsonValue link = o.value(QLatin1String("link"));
    if (link.isString())
    {
      item.SymLink = RelativeLink(item.Path, ToU(link.toString()));
      item.PosixAttrib = MY_LIN_S_IFLNK | 0777;
      _items.Add(item);
      continue;
    }

    const double dsize = o.value(QLatin1String("size")).toDouble(-1);
    if (!(dsize >= 0) || dsize > 9007199254740992.0)
      return S_FALSE;
    const UInt64 size = (UInt64)dsize;
    item.PosixAttrib = MY_LIN_S_IFREG |
        (o.value(QLatin1String("executable")).toBool() ? 0755 : 0644);
    if (o.value(QLatin1String("unpacked")).toBool())
    {
      item.Size = size;
      RINOK(AddUnpacked(item))
      _items.Add(item);
      continue;
    }

    bool ok = false;
    const UInt64 offset = o.value(QLatin1String("offset")).toString().toULongLong(&ok);
    if (!ok || offset > ((UInt64)1 << 62))
      return S_FALSE;
    item.SetStored(_dataStart + offset, size);
    const UInt64 end = _dataStart + offset + size;
    if (end > _end)
      _end = end;
    if (end > _fileSize)
      _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    const QJsonObject integrity = o.value(QLatin1String("integrity")).toObject();
    if (integrity.value(QLatin1String("algorithm")).toString() == QLatin1String("SHA256")
        && ParseHash(integrity.value(QLatin1String("hash")).toString(), item.Sha256))
      item.CheckType = kCheck_Sha256;
    _items.Add(item);
  }
  return S_OK;
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *callback)
{
  RINOK(GetStreamSize(stream, _fileSize))
  Byte h[kPrefixSize + 1];
  if (_fileSize < sizeof(h))
    return S_FALSE;
  RINOK(ReadAt(stream, 0, h, sizeof(h)))
  const UInt32 headerSize = GetUi32(h + 4);
  const UInt32 payloadSize = GetUi32(h + 8);
  const UInt32 jsonSize = GetUi32(h + 12);
  if (GetUi32(h) != 4 || headerSize < 8 || headerSize > kMaxHeader
      || payloadSize != headerSize - 4 || jsonSize > payloadSize - 4
      || h[kPrefixSize] != '{' || headerSize > _fileSize - 8)
    return S_FALSE;
  CByteBuffer json(jsonSize);
  RINOK(ReadAt(stream, kPrefixSize, json, jsonSize))
  const QJsonDocument doc = QJsonDocument::fromJson(
      QByteArray::fromRawData((const char *)(const Byte *)json, (qsizetype)jsonSize));
  const QJsonValue files = doc.object().value(QLatin1String("files"));
  if (!files.isObject())
    return S_FALSE;

  _dataStart = 8 + (UInt64)headerSize;
  _end = _dataStart;
  _unpackedDir = GetArcName(callback);
  _unpackedDir += ".unpacked/";
  _callback = callback;
  const HRESULT res = AddFolder(files.toObject(), UString());
  _callback = NULL;
  RINOK(res)
  _phySize = MyMin(_end, _fileSize);
  return S_OK;
}

static const Byte k_Signature[] = { 4, 0, 0, 0 };

REGISTER_ARC_I(
  "asar", "asar", NULL, 0xB8,
  k_Signature,
  0,
  0,
  NULL)

}}
