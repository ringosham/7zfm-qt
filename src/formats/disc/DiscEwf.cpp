// DiscEwf.cpp -- 7zfm-qt: forensic disk images in the Expert Witness
// format (EnCase, FTK Imager, ewfacquire .E01, SMART .s01), after Joachim
// Metz's "Expert Witness Compression Format specification" (libewf); no
// code of libewf's is used here.
//
//   A set of files, .E01 .E02 ... .E99 .EAA ...: each a 13-byte header,
//   then sections, whose descriptors give the next one's place. The first
//   file has the case's data ("header", "header2") and the medium's size
//   ("volume" or "disk"). "table" sections list where each chunk of sectors
//   (32 KB or so) is, zlib-compressed or plain with an Adler-32; "table2"
//   repeats one. "hash" and "digest" have the MD5 and SHA-1 of it all.
//
// The tables are read as they're needed, one at a time: a disk of some
// terabytes has many millions of chunks.
//
// EnCase 7's .Ex01 is another format, and .L01 holds files, not a disk;
// neither is read.

#include "DiscImage.h"

#include "Common/StringConvert.h"
#include "Common/UTFConvert.h"

#include "7zip/Common/RegisterArc.h"
#include "7zip/Common/StreamUtils.h"

#include "../common/ItemArchive.h"

#include <zlib.h>

#include <string.h>
#include <vector>

namespace NArchive {
namespace NDisc {
namespace NEwf {

using NItemArc::ReadAt;

static const Byte k_Signature[] = { 'E', 'V', 'F', 9, 0xD, 0xA, 0xFF, 0 };

static const unsigned kFileHeaderSize = 13;
static const unsigned kSectionSize = 76;
static const unsigned kTableHeaderSize = 24;
static const UInt32 kMaxChunk = 1 << 26;
static const unsigned kMaxFiles = 14295;      // up to .ZZZ
static const unsigned kMaxTable = 1 << 22;    // entries

static UInt32 Adler(const Byte *p, size_t size)
{
  return (UInt32)adler32(1, p, (uInt)size);
}

struct CTable
{
  UInt64 FirstChunk;
  UInt32 Num;
  unsigned File;
  UInt64 Pos;       // of its header
  UInt64 Mirror;    // table2's; 0: none
};

class CHandler Z7_final: public CBlockHandler
{
  CObjectVector<CMyComPtr<IInStream> > _files;
  std::vector<UInt64> _sizes;
  std::vector<CTable> _tables;
  UInt64 _numChunks;
  UInt64 _numSectors;
  UInt32 _sectorSize;
  Byte _media;

  // the table read last
  size_t _curTable;
  UInt64 _curBase;
  CByteBuffer _entries;
  size_t _overflow;       // from this entry on, offsets have 32 bits

  CByteBuffer _packed;

  void Close2() Z7_override
  {
    _files.Clear();
    _sizes.clear();
    _tables.clear();
    _entries.Free();
  }

  void ReadHeader(IInStream *stream, UInt64 pos, UInt64 size, bool unicode);
  HRESULT ReadFile(unsigned index, bool &last, bool &damaged);
  bool ReadTable(const CTable &t, UInt64 pos, bool checkFooter);
  HRESULT LoadTable(size_t index);
  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
public:
  HRESULT ReadBlock(UInt64 index, Byte *dest) Z7_override;
};

// ".E01" and on, in the case of the first one's letter; "" past the last
static UString FileExtension(wchar_t letter, unsigned number)
{
  UString s;
  if (number <= 99)
  {
    s += letter;
    s += (wchar_t)(L'0' + number / 10);
    s += (wchar_t)(L'0' + number % 10);
    return s;
  }
  number -= 100;
  const bool lower = letter >= L'a';
  const wchar_t a = lower ? L'a' : L'A';
  const unsigned first = (unsigned)(letter - a) + number / (26 * 26);
  if (first >= 26)
    return s;
  s += (wchar_t)(a + first);
  s += (wchar_t)(a + number / 26 % 26);
  s += (wchar_t)(a + number % 26);
  return s;
}

// what the examiner wrote, for the comment: a table with one row
void CHandler::ReadHeader(IInStream *stream, UInt64 pos, UInt64 size, bool unicode)
{
  if (size == 0 || size > (1 << 20) || !_comment.IsEmpty())
    return;
  CByteBuffer packed((size_t)size);
  if (ReadAt(stream, pos, packed, packed.Size()) != S_OK)
    return;
  CByteBuffer text(1 << 20);
  size_t len = 0;
  if (Inflate(packed, packed.Size(), text, text.Size(), 15, &len) != S_OK)
    return;
  UString u;
  if (unicode)
  {
    // UTF-16, with a byte order mark
    if (len < 2)
      return;
    const bool be = text[0] == 0xFE;
    for (size_t i = 2; i + 2 <= len; i += 2)
      u += (wchar_t)(be ? (text[i] << 8) | text[i + 1] : text[i] | (text[i + 1] << 8));
  }
  else
  {
    AString a;
    a.SetFrom_CalcLen((const char *)(const Byte *)text, (unsigned)len);
    if (!ConvertUTF8ToUnicode(a, u))
      u = MultiByteToUnicodeString(a, CP_ACP);
  }
  UStringVector lines;
  UString line;
  for (unsigned i = 0; i <= u.Len() && lines.Size() < 4; i++)
  {
    if (i == u.Len() || u[i] == L'\n')
    {
      lines.Add(line);
      line.Empty();
    }
    else if (u[i] != L'\r')
      line += u[i];
  }
  if (lines.Size() < 4)
    return;
  UStringVector fields[2];
  for (unsigned k = 0; k < 2; k++)
  {
    const UString &s = lines[2 + k];
    UString f;
    for (unsigned i = 0; i <= s.Len(); i++)
      if (i == s.Len() || s[i] == L'\t')
      {
        fields[k].Add(f);
        f.Empty();
      }
      else
        f += s[i];
  }
  static const struct { const char *Id; const char *Name; } k_Fields[] =
  {
    { "c", "Case number" },
    { "n", "Evidence number" },
    { "a", "Description" },
    { "e", "Examiner" },
    { "t", "Notes" }
  };
  for (const auto &k: k_Fields)
    FOR_VECTOR (i, fields[0])
      if (fields[0][i].IsEqualTo(k.Id) && i < fields[1].Size() && !fields[1][i].IsEmpty())
      {
        if (!_comment.IsEmpty())
          _comment += L'\n';
        _comment += k.Name;
        _comment += L':';
        _comment += L' ';
        _comment += fields[1][i];
      }
}

// the sections of a file; (last): it ends the set
HRESULT CHandler::ReadFile(unsigned index, bool &last, bool &damaged)
{
  IInStream *stream = _files[index];
  const UInt64 fileSize = _sizes[index];
  UInt64 pos = kFileHeaderSize;
  last = false;
  damaged = true;
  for (;;)
  {
    Byte d[kSectionSize];
    if (pos + kSectionSize > fileSize)
      return S_OK;
    RINOK(ReadAt(stream, pos, d, sizeof(d)))
    if (Adler(d, 72) != GetLe32(d + 72))
      return S_OK;
    char type[17];
    memcpy(type, d, 16);
    type[16] = 0;
    const UInt64 next = GetLe64(d + 16);
    const UInt64 data = pos + kSectionSize;
    UInt64 size = GetLe64(d + 24);
    // the first versions leave the size out
    if (size < kSectionSize && next > data)
      size = next - pos;
    size = size > kSectionSize ? size - kSectionSize : 0;
    if (size > fileSize - data)
      size = fileSize - data;

    if (strcmp(type, "header2") == 0)
      ReadHeader(stream, data, size, true);
    else if (strcmp(type, "header") == 0)
      ReadHeader(stream, data, size, false);
    else if ((strcmp(type, "volume") == 0 || strcmp(type, "disk") == 0 || strcmp(type, "data") == 0)
        && _blockSize == 0)
    {
      Byte v[1052];
      const bool small = size < sizeof(v);
      const size_t vs = small ? 94 : sizeof(v);
      if (size < vs)
        return S_OK;
      RINOK(ReadAt(stream, data, v, vs))
      if (Adler(v, vs - 4) != GetLe32(v + vs - 4))
        return S_OK;
      const UInt32 perChunk = GetLe32(v + 8);
      _sectorSize = GetLe32(v + 12);
      _numSectors = small ? GetLe32(v + 16) : GetLe64(v + 16);
      _media = small ? 1 : v[0];
      if (perChunk == 0 || _sectorSize == 0 || perChunk > kMaxChunk || _sectorSize > kMaxChunk
          || (UInt64)perChunk * _sectorSize > kMaxChunk || _numSectors > ((UInt64)1 << 60) / _sectorSize)
        return S_FALSE;
      _blockSize = perChunk * _sectorSize;
    }
    else if (strcmp(type, "table") == 0 || strcmp(type, "table2") == 0)
    {
      Byte h[kTableHeaderSize];
      if (size < sizeof(h))
        return S_OK;
      RINOK(ReadAt(stream, data, h, sizeof(h)))
      const bool ok = Adler(h, 20) == GetLe32(h + 20);
      const UInt32 num = GetLe32(h);
      if (type[5] == '2')
      {
        // of the table before it
        if (ok && !_tables.empty() && _tables.back().File == index && _tables.back().Num == num)
          _tables.back().Mirror = data;
      }
      else
      {
        if (!ok || num > kMaxTable || (UInt64)num * 4 > fileSize - data - sizeof(h))
          return S_OK;
        if (num != 0)
        {
          CTable t;
          t.FirstChunk = _numChunks;
          t.Num = num;
          t.File = index;
          t.Pos = data;
          t.Mirror = 0;
          _tables.push_back(t);
          _numChunks += num;
        }
      }
    }
    else if (strcmp(type, "hash") == 0 || strcmp(type, "digest") == 0)
    {
      const bool digest = type[0] == 'd';
      Byte h[80];
      const size_t hs = digest ? 80 : 36;
      if (size >= hs)
      {
        RINOK(ReadAt(stream, data, h, hs))
        if (Adler(h, hs - 4) == GetLe32(h + hs - 4))
        {
          static const Byte k_Zeros[20] = { 0 };
          if (memcmp(h, k_Zeros, 16) != 0)
            _md5.CopyFrom(h, 16);
          if (digest && memcmp(h + 16, k_Zeros, 20) != 0)
            _sha1.CopyFrom(h + 16, 20);
        }
      }
    }
    else if (strcmp(type, "done") == 0 || strcmp(type, "next") == 0)
    {
      last = type[0] == 'd';
      damaged = false;
      if (index == 0 && last)
        _phySize = data;
      return S_OK;
    }
    if (next <= pos)
      return S_OK;
    pos = next;
  }
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *callback)
{
  Byte h[kFileHeaderSize];
  _numChunks = _numSectors = 0;
  _sectorSize = 0;
  _media = 1;
  _curTable = (size_t)(ptrdiff_t)-1;
  RINOK(ReadAt(stream, 0, h, sizeof(h)))
  if (memcmp(h, k_Signature, sizeof(k_Signature)) != 0 || h[8] != 1)
    return S_FALSE;

  const UString arcName = GetArcName(callback);
  const int dot = arcName.ReverseFind_Dot();
  wchar_t letter = 0;
  if (dot >= 0 && (unsigned)dot + 4 == arcName.Len())
    letter = arcName[(unsigned)dot + 1];
  if (!((letter >= L'a' && letter <= L'z') || (letter >= L'A' && letter <= L'Z')))
    letter = 0;
  if (GetLe16(h + 9) != 1)
  {
    // another file of the set: from the first one on, if it's there
    if (letter == 0)
      return S_FALSE;
    if (GetLe16(h + 9) > 99)
      letter = letter >= L'a' ? L'e' : L'E';
    CMyComPtr<IInStream> first;
    RINOK(OpenSibling(callback, ReplaceExtension(arcName, letter == L's' ? "s01" : letter == L'S' ? "S01" : "E01"), NULL, first))
    if (!first)
      return S_FALSE;
    _files.Add(first);
  }
  else
    _files.Add(CMyComPtr<IInStream>(stream));

  bool damaged = false;
  for (unsigned i = 0;; i++)
  {
    UInt64 size;
    RINOK(StreamSize(_files[i], size))
    _sizes.push_back(size);
    RINOK(ReadAt(_files[i], 0, h, sizeof(h)))
    if (memcmp(h, k_Signature, sizeof(k_Signature)) != 0 || GetLe16(h + 9) != i + 1)
    {
      if (i == 0)
        return S_FALSE;
      damaged = true;
      break;
    }
    bool last;
    RINOK(ReadFile(i, last, damaged))
    if (_blockSize == 0)
      return S_FALSE;
    if (last || damaged)
      break;
    CMyComPtr<IInStream> next;
    const UString ext = letter == 0 || i + 2 > kMaxFiles ? UString() : FileExtension(letter, i + 2);
    if (!ext.IsEmpty())
    {
      UString name = arcName;
      name.DeleteFrom((unsigned)dot + 1);
      name += ext;
      RINOK(OpenSibling(callback, name, NULL, next))
    }
    if (!next)
    {
      damaged = true;     // a file is missing
      break;
    }
    _files.Add(next);
  }
  if (_media == 0x0E)
    return S_FALSE;       // files
  _size = _numSectors * _sectorSize;
  if (_size == 0)
    _size = _numChunks * _blockSize;
  if (damaged || _numChunks * _blockSize < _size)
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
  _packed.Alloc(_blockSize + _blockSize / 8 + 1024);
  _name = arcName.IsEmpty() ? UString(L"image") : BaseName(arcName);
  _name += _media == 3 ? ".iso" : ".img";
  _method = "Deflate";
  return S_OK;
}

// (_entries), if the table's checksum is right
bool CHandler::ReadTable(const CTable &t, UInt64 pos, bool checkFooter)
{
  Byte h[kTableHeaderSize];
  IInStream *stream = _files[t.File];
  if (ReadAt(stream, pos, h, sizeof(h)) != S_OK || Adler(h, 20) != GetLe32(h + 20) || GetLe32(h) != t.Num)
    return false;
  _curBase = GetLe64(h + 8);
  const size_t size = (size_t)t.Num * 4;
  _entries.AllocAtLeast(size + 4);
  size_t got = size + 4;
  if (InStream_SeekSet(stream, pos + sizeof(h)) != S_OK || ReadStream(stream, _entries, &got) != S_OK || got < size)
    return false;
  return !checkFooter || (got == size + 4 && Adler(_entries, size) == GetLe32((const Byte *)_entries + size));
}

HRESULT CHandler::LoadTable(size_t index)
{
  if (_curTable == index)
    return S_OK;
  _curTable = (size_t)(ptrdiff_t)-1;
  const CTable &t = _tables[index];
  // SMART's tables have no checksum
  if (!ReadTable(t, t.Pos, true)
      && (t.Mirror == 0 || !ReadTable(t, t.Mirror, true))
      && (t.Mirror != 0 || !ReadTable(t, t.Pos, false)))
    return S_FALSE;
  // EnCase 6.7 let offsets run past 31 bits: from there on the top bit is
  // theirs, and the chunks are plain
  _overflow = t.Num;
  UInt32 prev = 0;
  for (UInt32 i = 0; i < t.Num; i++)
  {
    const UInt32 v = GetLe32((const Byte *)_entries + (size_t)i * 4) & 0x7FFFFFFF;
    if (v < prev)
    {
      _overflow = i;
      break;
    }
    prev = v;
  }
  _curTable = index;
  return S_OK;
}

HRESULT CHandler::ReadBlock(UInt64 index, Byte *dest)
{
  if (index >= _numChunks)
  {
    _unavailable = true;
    return S_FALSE;
  }
  size_t lo = 0, hi = _tables.size();
  while (hi - lo > 1)
  {
    const size_t mid = (lo + hi) / 2;
    if (_tables[mid].FirstChunk <= index)
      lo = mid;
    else
      hi = mid;
  }
  RINOK(LoadTable(lo))
  const CTable &t = _tables[lo];
  const size_t i = (size_t)(index - t.FirstChunk);
  UInt32 v = GetLe32((const Byte *)_entries + i * 4);
  const bool wide = i >= _overflow;
  const bool compressed = !wide && (v & 0x80000000) != 0;
  if (!wide)
    v &= 0x7FFFFFFF;
  const UInt64 pos = _curBase + v;
  const UInt64 fileSize = _sizes[t.File];
  if (pos >= fileSize)
    return S_FALSE;
  const size_t expected = (size_t)MyMin((UInt64)_blockSize, _size - index * _blockSize);
  size_t len = (size_t)MyMin(fileSize - pos, (UInt64)_packed.Size());
  // up to the next chunk
  if (i + 1 < t.Num)
  {
    UInt32 n = GetLe32((const Byte *)_entries + (i + 1) * 4);
    if (i + 1 < _overflow)
      n &= 0x7FFFFFFF;
    if (n > v && n - v < len)
      len = n - v;
  }
  IInStream *stream = _files[t.File];
  if (compressed)
  {
    RINOK(ReadAt(stream, pos, _packed, len))
    size_t written = 0;
    RINOK(Inflate(_packed, len, dest, _blockSize, 15, &written))
    return written >= expected ? S_OK : S_FALSE;
  }
  // the last one may be shorter, or filled up
  size_t size = _blockSize;
  if (len < size + 4)
    size = expected;
  if (len < size + 4)
    return S_FALSE;
  RINOK(ReadAt(stream, pos, _packed, size + 4))
  if (Adler(_packed, size) != GetLe32((const Byte *)_packed + size))
  {
    if (size == expected || Adler(_packed, expected) != GetLe32((const Byte *)_packed + expected))
      return S_FALSE;
    size = expected;
  }
  memcpy(dest, _packed, size);
  return S_OK;
}

REGISTER_ARC_I("EWF", "e01 s01", NULL, 0xBE, k_Signature, 0, 0, NULL)

}}}
