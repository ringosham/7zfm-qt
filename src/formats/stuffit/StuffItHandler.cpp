// StuffItHandler.cpp -- 7zfm-qt: StuffIt archives, read only: StuffIt 1.5
// to 4.5 (.sit), StuffIt 5 to 8 (.sit) and StuffIt X (.sitx), also
// self-extracting (.sea, .exe) and in MacBinary (.bin) or AppleSingle.
//
// The formats as XADMaster (The Unarchiver) reads them, with what StuffIt X
// archives made on a Mac add to the file list (field 10).
// Copyright (c) 2017-present, MacPaw Way Ltd. All rights reserved.
// GNU Lesser General Public License 2.1 or later: see LICENSE.xadmaster.
//
// A file's resource fork comes out as "._name" beside it, in AppleDouble
// form with its type and creator, as macOS writes it on other file
// systems. Passwords: StuffIt's DES (1.5 to 4.5) and RC4 (5 to 8) are
// read; StuffIt X's encryption isn't, nor files it recompressed as JPEG.

#include "SitCodecs.h"

#include "../common/ItemArchive.h"

#include "Common/ComTry.h"
#include "Common/StringConvert.h"
#include "Common/UTFConvert.h"

#include "Windows/TimeUtils.h"

#include "7zip/Common/RegisterArc.h"
#include "7zip/Common/StreamUtils.h"
#include "7zip/PropID.h"

#include "C/7zCrc.h"
#include "C/Md5.h"

#include "SitTables.h"

#include <iconv.h>
#include <map>
#include <stdio.h>
#include <mutex>
#include <time.h>

using namespace NWindows;

namespace NArchive {
namespace NStuffIt {

using namespace NItemArc;

static UInt32 Be16(const Byte *p) { return ((UInt32)p[0] << 8) | p[1]; }
static UInt32 Be32(const Byte *p) { return (Be16(p) << 16) | Be16(p + 2); }

static const unsigned kMaxItems = 1 << 20;

static AString Text(const Byte *p, size_t size)
{
  AString a;
  a.SetFrom((const char *)p, (unsigned)size);
  return a;
}

enum EKind
{
  kKind_Sit,      // 1.5 to 4.5
  kKind_Sit5,     // 5 to 8
  kKind_Sitx
};

// a fork, as DecodePiece needs it
struct CFork
{
  Byte Method;        // sit; sitx: none
  bool Encrypted;
  bool HasCrc;
  UInt32 Crc;         // CRC-16
  Byte Key[16];       // the entry's key: 16 bytes (sit), 5 (sit5)
  UInt32 Padding;     // sit: what DES's blocks added
  int Stream;         // sitx: the stream it is part of (-1: missing)
  UInt64 StreamPos;   // ... and where
};

// sitx: a data element, the forks of one or more files in one
struct CStream
{
  UInt64 Start, End;    // the chunks in the archive
  UInt64 Size;
  Int64 Method, Check, Filter, Crypt;
  bool HasCrc;
  UInt32 Crc;           // CRC-32 of all of it
};

// ---------- names and times ----------

static UString MacName(const AString &a)
{
  UString u;
  if (!Check_UTF8_Buf(a, a.Len(), false) || !ConvertUTF8ToUnicode(a, u))
    u = FromCodePage(a, 10000);
  // a Mac name's '/' is ':' in a POSIX path, as macOS shows it
  u.Replace(L'/', L':');
  if (u.IsEmpty())
    u = L"[no name]";
  return u;
}

// seconds since 1904, local time
static bool MacTime(UInt32 t, FILETIME &ft)
{
  if (t == 0)
    return false;
  time_t naive = (time_t)((Int64)t - 2082844800);
  struct tm tm;
  if (!gmtime_r(&naive, &tm))
    return false;
  tm.tm_isdst = -1;
  const time_t utc = mktime(&tm);
  NTime::UnixTime64_To_FileTime((Int64)(utc == (time_t)-1 ? naive : utc), ft);
  return true;
}

static AString ToMacRoman(const UString &u)
{
  AString utf;
  ConvertUnicodeToUTF8(u, utf);
  const iconv_t cd = iconv_open("MACINTOSH", "UTF-8");
  if (cd == (iconv_t)-1)
    return utf;
  CByteBuffer out((size_t)utf.Len() + 4);
  char *in = const_cast<char *>(utf.Ptr());
  size_t inLeft = utf.Len();
  char *o = (char *)(Byte *)out;
  size_t outLeft = out.Size() - 1;
  const size_t r = iconv(cd, &in, &inLeft, &o, &outLeft);
  iconv_close(cd);
  if (r == (size_t)-1 || inLeft != 0)
    return utf;
  *o = 0;
  return AString((const char *)(const Byte *)out);
}

// ---------- the archive's own resource fork ----------

// resource (type, id) of a resource fork
static bool FindResource(const CByteBuffer &fork, UInt32 type, unsigned id, CByteBuffer &out)
{
  const Byte *p = fork;
  const size_t size = fork.Size();
  if (size < 16)
    return false;
  const UInt32 dataOff = Be32(p), mapOff = Be32(p + 4);
  if (mapOff > size || size - mapOff < 30 || dataOff > size)
    return false;
  const Byte *map = p + mapOff;
  const size_t mapSize = size - mapOff;
  const UInt32 typeList = Be16(map + 24);
  if (typeList + 2 > mapSize)
    return false;
  const unsigned numTypes = Be16(map + typeList) + 1;
  for (unsigned i = 0; i < numTypes; i++)
  {
    const size_t t = typeList + 2 + (size_t)i * 8;
    if (t + 8 > mapSize)
      return false;
    if (Be32(map + t) != type)
      continue;
    const unsigned num = Be16(map + t + 4) + 1;
    const size_t refs = typeList + Be16(map + t + 6);
    for (unsigned k = 0; k < num; k++)
    {
      const size_t r = refs + (size_t)k * 12;
      if (r + 12 > mapSize)
        return false;
      if (Be16(map + r) != id)
        continue;
      const size_t d = (size_t)dataOff + (Be32(map + r + 4) & 0xFFFFFF);
      if (d + 4 > size || Be32(p + d) > size - d - 4)
        return false;
      out.CopyFrom(p + d + 4, Be32(p + d));
      return true;
    }
  }
  return false;
}

// the resource fork of an AppleDouble or AppleSingle file
static bool AppleFork(const Byte *p, size_t size, UInt32 entryId, UInt64 &offset, UInt64 &len)
{
  if (size < 26 || (Be32(p) != 0x00051607 && Be32(p) != 0x00051600))
    return false;
  const unsigned num = Be16(p + 24);
  for (unsigned i = 0; i < num && 26 + (size_t)i * 12 + 12 <= size; i++)
  {
    const Byte *e = p + 26 + i * 12;
    if (Be32(e) == entryId)
    {
      offset = Be32(e + 4);
      len = Be32(e + 8);
      return true;
    }
  }
  return false;
}

// ---------- StuffIt's DES, for the keys ----------

static UInt32 Ror(UInt32 v, unsigned n) { return (v >> n) | (v << (32 - n)); }

static UInt32 Reverse(UInt32 v)
{
  UInt32 r = 0;
  for (unsigned i = 0; i < 32; i++, v >>= 1)
    r = (r << 1) | (v & 1);
  return r;
}

struct CDesKey { UInt32 Sub[16][2]; };

static UInt32 Nibble(const Byte key[8], unsigned n)
{
  return (key[(n & 15) >> 1] >> (((n ^ 1) & 1) << 2)) & 15;
}

static void DesSetKey(const Byte key[8], CDesKey &k)
{
  for (unsigned i = 0; i < 16; i++)
  {
    UInt32 s1 = (Nibble(key, i) >> 2) | (Nibble(key, i + 13) << 2);
    s1 |= ((Nibble(key, i + 11) >> 2) | (Nibble(key, i + 6) << 2)) << 8;
    s1 |= ((Nibble(key, i + 3) >> 2) | (Nibble(key, i + 10) << 2)) << 16;
    s1 |= ((Nibble(key, i + 8) >> 2) | (Nibble(key, i + 1) << 2)) << 24;
    UInt32 s0 = (Nibble(key, i + 9) | (Nibble(key, i) << 4)) & 0x3F;
    s0 |= ((Nibble(key, i + 2) | (Nibble(key, i + 11) << 4)) & 0x3F) << 8;
    s0 |= ((Nibble(key, i + 14) | (Nibble(key, i + 3) << 4)) & 0x3F) << 16;
    s0 |= ((Nibble(key, i + 5) | (Nibble(key, i + 8) << 4)) & 0x3F) << 24;
    k.Sub[i][0] = Reverse(s1);
    k.Sub[i][1] = Reverse(s0);
  }
}

static void DesRound(UInt32 &left, UInt32 right, const UInt32 *sub)
{
  const UInt32 u = right ^ sub[0];
  const UInt32 t = Ror(right, 4) ^ sub[1];
  left ^= k_DesSp[0][(u >> 2) & 0x3F] ^ k_DesSp[2][(u >> 10) & 0x3F]
      ^ k_DesSp[4][(u >> 18) & 0x3F] ^ k_DesSp[6][(u >> 26) & 0x3F]
      ^ k_DesSp[1][(t >> 2) & 0x3F] ^ k_DesSp[3][(t >> 10) & 0x3F]
      ^ k_DesSp[5][(t >> 18) & 0x3F] ^ k_DesSp[7][(t >> 26) & 0x3F];
}

static void SetBe32(Byte *p, UInt32 v)
{
  p[0] = (Byte)(v >> 24); p[1] = (Byte)(v >> 16); p[2] = (Byte)(v >> 8); p[3] = (Byte)v;
}

static void DesCrypt(Byte data[8], const CDesKey &k, bool encrypt)
{
  UInt32 left = Ror(Reverse(Be32(data)), 29);
  UInt32 right = Ror(Reverse(Be32(data + 4)), 29);
  if (encrypt)
    for (unsigned i = 0; i < 16; i += 2)
    {
      DesRound(left, right, k.Sub[i]);
      DesRound(right, left, k.Sub[i + 1]);
    }
  else
    for (int i = 15; i > 0; i -= 2)
    {
      DesRound(left, right, k.Sub[i]);
      DesRound(right, left, k.Sub[i - 1]);
    }
  SetBe32(data, Reverse(Ror(right, 3)));
  SetBe32(data + 4, Reverse(Ror(left, 3)));
}

// the archive's key and IV from the password and MKey: false if the
// password is wrong
static bool SitArchiveKey(const AString &password, const Byte mkey[8], Byte key[8], Byte iv[8])
{
  static const Byte k_Init[8] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF };
  memcpy(key, k_Init, 8);
  CDesKey ks;
  DesSetKey(key, ks);
  const size_t len = password.Len();
  for (size_t x = 0; ; )
  {
    Byte block[8] = { 0 };
    const size_t done = x * 8;
    if (done < len)
      memcpy(block, password.Ptr() + done, len - done >= 8 ? 8 : len - done);
    for (unsigned i = 0; i < 8; i++)
      key[i] ^= block[i] & 0x7F;
    DesCrypt(key, ks, true);
    // each 8 bytes once (XADMaster takes 8 bytes twice)
    if (++x * 8 >= len)
      break;
  }
  memcpy(iv, mkey, 8);
  DesSetKey(key, ks);
  DesCrypt(iv, ks, false);
  Byte check[8] = { 0, 0, 0, 0, 0, 0, 0, 4 };
  memcpy(check, iv, 4);
  DesCrypt(check, ks, true);
  return memcmp(check + 4, iv + 4, 4) == 0;
}

static void SitDecrypt(const Byte archiveKey[8], const Byte archiveIv[8], const Byte entryKey[16],
    Byte *data, size_t size)
{
  Byte fileKey[8], fileIv[8];
  memcpy(fileKey, entryKey, 8);
  memcpy(fileIv, entryKey + 8, 8);
  CDesKey ks;
  DesSetKey(archiveKey, ks);
  DesCrypt(fileKey, ks, false);
  for (unsigned i = 0; i < 8; i++)
    fileKey[i] ^= archiveIv[i];
  DesSetKey(fileKey, ks);
  DesCrypt(fileIv, ks, false);
  const UInt32 a = Be32(fileKey), b = Be32(fileKey + 4);
  UInt32 c = Be32(fileIv), d = Be32(fileIv + 4);
  for (size_t i = 0; i + 8 <= size; i += 8)
  {
    const UInt32 left = Be32(data + i), right = Be32(data + i + 4);
    SetBe32(data + i, left ^ a ^ c);
    SetBe32(data + i + 4, right ^ b ^ d);
    c = d;
    d = Ror(left ^ right ^ a ^ b ^ d, 1);
  }
}

static void Rc4(const Byte *key, unsigned keyLen, Byte *data, size_t size)
{
  Byte s[256];
  for (unsigned i = 0; i < 256; i++)
    s[i] = (Byte)i;
  for (unsigned i = 0, j = 0; i < 256; i++)
  {
    j = (j + s[i] + key[i % keyLen]) & 255;
    const Byte t = s[i]; s[i] = s[j]; s[j] = t;
  }
  Byte i = 0, j = 0;
  for (size_t k = 0; k < size; k++)
  {
    i++;
    const Byte a = s[i];
    j = (Byte)(j + a);
    const Byte b = s[j];
    s[i] = b;
    s[j] = a;
    data[k] ^= s[(Byte)(a + b)];
  }
}

static void Md5_5(const Byte *data, size_t size, Byte out[5])
{
  CMd5 md5;
  Md5_Init(&md5);
  Md5_Update(&md5, data, size);
  Byte d[MD5_DIGEST_SIZE];
  Md5_Final(&md5, d);
  memcpy(out, d, 5);
}

// ---------- sitx: bits from the archive ----------

class CBits
{
  IInStream *_stream;
  UInt64 _size;
  CByteBuffer _buf;
  UInt64 _bufStart;
  size_t _bufLen;
  UInt64 _bit;      // position, in bits
  HRESULT _res;

  Byte ByteAt(UInt64 pos)
  {
    if (pos < _bufStart || pos >= _bufStart + _bufLen)
    {
      if (pos >= _size || _res != S_OK)
      {
        Bad = true;
        return 0;
      }
      _bufStart = pos;
      _bufLen = (size_t)MyMin((UInt64)_buf.Size(), _size - pos);
      const HRESULT r = ReadAt(_stream, pos, _buf, _bufLen);
      if (r != S_OK)
      {
        _res = r == S_FALSE ? S_OK : r;
        _bufLen = 0;
        Bad = true;
        return 0;
      }
    }
    return _buf[(size_t)(pos - _bufStart)];
  }
public:
  bool Bad;

  void Init(IInStream *stream, UInt64 size, UInt64 pos)
  {
    _stream = stream;
    _size = size;
    _buf.Alloc(1 << 16);
    _bufStart = _bufLen = 0;
    _bit = pos << 3;
    _res = S_OK;
    Bad = false;
  }
  HRESULT Res() const { return _res; }
  UInt64 BytePos() const { return (_bit + 7) >> 3; }
  void Align() { _bit = (_bit + 7) & ~(UInt64)7; }
  unsigned Bit()
  {
    const unsigned b = (ByteAt(_bit >> 3) >> (_bit & 7)) & 1;
    _bit++;
    return b;
  }
  UInt32 Byte8()
  {
    UInt32 v = 0;
    for (unsigned i = 0; i < 8; i++)
      v |= (UInt32)Bit() << i;
    return v;
  }
  UInt64 P2()
  {
    unsigned n = 1;
    while (Bit() != 0)
      if (++n >= 64 || Bad)
      {
        Bad = true;
        return 0;
      }
    UInt64 v = 0;
    for (unsigned i = 0; n != 0; i++)
    {
      if (i >= 64 || Bad)
      {
        Bad = true;
        return 0;
      }
      if (Bit() != 0)
      {
        n--;
        v |= (UInt64)1 << i;
      }
    }
    return v - 1;
  }
  void SkipBytes(UInt64 n)
  {
    Align();
    if (n > _size || BytePos() > _size - n)
    {
      Bad = true;
      n = 0;
    }
    _bit += n << 3;
  }
  UInt32 Be32Aligned()
  {
    Align();
    UInt32 v = 0;
    for (unsigned i = 0; i < 4; i++)
    {
      v = (v << 8) | ByteAt(_bit >> 3);
      _bit += 8;
    }
    return v;
  }
};

// ---------- the handler ----------

class CHandler Z7_final: public CHandlerBase
{
  EKind _kind;
  CRecordVector<CFork> _forks;
  CRecordVector<CStream> _streams;
  CObjectVector<UString> _comments;   // the items' (CItem::Aux - 1)
  bool _anyEncrypted;
  bool _hasComments;
  CByteBuffer _arcRsrc;               // the archive's own resource fork

  // passwords
  bool _askedPassword;
  bool _passwordSet;
  UString _password;
  bool _keyMade;
  bool _keyOk;
  Byte _arcKey[8], _arcIv[8];         // sit
  Byte _sit5Hash[5];                  // sit5: of the password's key
  bool _hasMKey;
  Byte _mkey[8];

  // sitx: the last stream decoded
  std::mutex _cacheLock;
  int _cachedStream;
  CByteBuffer _cached;

  HRESULT OpenSit(IInStream *stream, UInt64 base, UInt64 end);
  HRESULT OpenSit5(IInStream *stream, UInt64 base, UInt64 end);
  HRESULT OpenSitx(IInStream *stream, UInt64 base, UInt64 end);
  void AddFile(const UString &path, const UString &comment, const FILETIME *mtime,
      const Byte finder[32], int dataFork, UInt64 dataSize, UInt64 dataPack, UInt64 dataPos,
      int rsrcFork, UInt64 rsrcSize, UInt64 rsrcPack, UInt64 rsrcPos, const char *method,
      bool encrypted);
  void AddDir(const UString &path, const FILETIME *mtime, const UString &comment);
  int AddComment(const UString &comment);
  HRESULT DecodeStream(int index, CByteBuffer &packed, Byte *dest, UInt64 pos, size_t size);
  bool CheckPassword();
protected:
  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
  void Close2() Z7_override;
  HRESULT LoadPieces(unsigned index) Z7_override;
  HRESULT BeforeExtract(const UInt32 *indices, UInt32 numItems, IArchiveExtractCallback *callback) Z7_override;
  void GetPropList(const Byte *&props, UInt32 &num) const Z7_override;
  void GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop) Z7_override;
public:
  CHandler(): _kind(kKind_Sit), _anyEncrypted(false), _hasComments(false), _cachedStream(-1) {}
  HRESULT DecodePiece(const CItem &item, const CPiece &piece, CByteBuffer &packed, Byte *dest) Z7_override;
};

static const Byte kProps[] =
{
  kpidPath,
  kpidIsDir,
  kpidSize,
  kpidPackSize,
  kpidMTime,
  kpidMethod,
  kpidEncrypted,
  kpidComment
};

void CHandler::GetPropList(const Byte *&props, UInt32 &num) const
{
  props = kProps;
  num = Z7_ARRAY_SIZE(kProps) - (_hasComments ? 0 : 1);
}

void CHandler::GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop)
{
  if (propID == kpidComment && item.Aux != 0 && item.Aux <= _comments.Size())
    prop = _comments[(unsigned)item.Aux - 1];
}

void CHandler::Close2()
{
  _forks.Clear();
  _streams.Clear();
  _comments.Clear();
  _arcRsrc.Free();
  _anyEncrypted = _hasComments = false;
  _askedPassword = _passwordSet = _keyMade = _keyOk = _hasMKey = false;
  _password.Empty();
  std::lock_guard<std::mutex> lock(_cacheLock);
  _cachedStream = -1;
  _cached.Free();
}

int CHandler::AddComment(const UString &comment)
{
  if (comment.IsEmpty())
    return 0;
  _hasComments = true;
  _comments.Add(comment);
  return (int)_comments.Size();
}

void CHandler::AddDir(const UString &path, const FILETIME *mtime, const UString &comment)
{
  CItem &item = _items.AddNew();
  item.Path = path;
  item.IsDir = true;
  if (mtime)
  {
    item.MTime = *mtime;
    item.MTime_Defined = true;
  }
  item.Aux = (UInt64)AddComment(comment);
}

// the data fork as (path), the resource fork, if any, as AppleDouble ._name
void CHandler::AddFile(const UString &path, const UString &comment, const FILETIME *mtime,
    const Byte finder[32], int dataFork, UInt64 dataSize, UInt64 dataPack, UInt64 dataPos,
    int rsrcFork, UInt64 rsrcSize, UInt64 rsrcPack, UInt64 rsrcPos, const char *method,
    bool encrypted)
{
  const int comm = AddComment(comment);
  for (unsigned k = 0; k < 2; k++)
  {
    const int fork = k == 0 ? dataFork : rsrcFork;
    const UInt64 size = k == 0 ? dataSize : rsrcSize;
    if (k == 1 && (fork < 0 || size == 0))
      break;
    CItem &item = _items.AddNew();
    item.Path = path;
    if (mtime)
    {
      item.MTime = *mtime;
      item.MTime_Defined = true;
    }
    item.Aux = (UInt64)comm;
    item.Encrypted = encrypted;
    if (method)
      item.Method = method;
    if (k == 1)
    {
      const int slash = path.ReverseFind(L'/');
      item.Path.Insert((unsigned)(slash + 1), L"._");
      // AppleDouble: the Finder's information, then the fork
      const unsigned kHeader = 26 + 2 * 12 + 32;
      item.Inline.Alloc(kHeader);
      Byte *p = item.Inline;
      memset(p, 0, kHeader);
      SetBe32(p, 0x00051607);
      SetBe32(p + 4, 0x00020000);
      p[25] = 2;
      SetBe32(p + 26, 9);
      SetBe32(p + 30, 50);
      SetBe32(p + 34, 32);
      SetBe32(p + 38, 2);
      SetBe32(p + 42, kHeader);
      SetBe32(p + 46, (UInt32)size);
      memcpy(p + 50, finder, 32);
      item.AddPiece(0, kHeader, kHeader, kMethod_Inline);
    }
    if (fork >= 0 && size != 0)
    {
      const CFork &f = _forks[(unsigned)fork];
      const UInt64 pack = k == 0 ? dataPack : rsrcPack;
      const UInt64 pos = k == 0 ? dataPos : rsrcPos;
      if (_kind != kKind_Sitx && f.Method == kSit_Copy && !f.Encrypted)
      {
        item.AddPiece(pos, size, size, kMethod_Stored);
        if (k == 0 && f.HasCrc)
        {
          item.CheckType = kCheck_Crc16;
          item.Check = f.Crc;
        }
      }
      else
        item.AddPiece(pos, pack, size, kMethod_Custom, (UInt64)fork);
      item.PackSize = pack;
      if (_kind == kKind_Sitx)
      {
        // its share of the stream it is in
        item.PackSize = 0;
        if (f.Stream >= 0)
        {
          const CStream &s = _streams[(unsigned)f.Stream];
          if (s.Size != 0)
            item.PackSize = (s.End - s.Start) * size / s.Size;
        }
      }
    }
  }
}

static const UInt32 kSitHeaderSize = 112;

HRESULT CHandler::OpenSit(IInStream *stream, UInt64 base, UInt64 end)
{
  Byte h[22];
  RINOK(ReadAt(stream, base, h, sizeof(h)))
  UInt64 total = Be32(h + 6);
  if (total > end - base)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    total = end - base;
  }
  _phySize = base + total;
  UString dir;
  unsigned depth = 0;
  for (UInt64 pos = base + 22; pos + kSitHeaderSize <= base + total;)
  {
    Byte e[kSitHeaderSize];
    RINOK(ReadAt(stream, pos, e, kSitHeaderSize))
    if (Crc16Update(0, e, 110) != Be16(e + 110))
    {
      _errorFlags |= kpv_ErrorFlags_HeadersError;
      break;
    }
    pos += kSitHeaderSize;
    const unsigned rMethod = e[0], dMethod = e[1];
    AString rawName;
    rawName.SetFrom((const char *)e + 3, MyMin(e[2], (Byte)31));
    UString path = dir;
    path += MacName(rawName);
    FILETIME mtime;
    const bool hasTime = MacTime(Be32(e + 80), mtime);
    const unsigned folder = (dMethod & 0x6F) == 0x20 || (rMethod & 0x6F) == 0x20 ? 1
        : (dMethod & 0x6F) == 0x21 || (rMethod & 0x6F) == 0x21 ? 2 : 0;
    if (folder == 1)
    {
      if (_items.Size() >= kMaxItems || ++depth > 1000)
        return S_FALSE;
      AddDir(path, hasTime ? &mtime : NULL, UString());
      dir = path;
      dir.Add_Char('/');
      continue;
    }
    if (folder == 2)
    {
      if (depth != 0)
      {
        depth--;
        dir.DeleteBack();
        const int slash = dir.ReverseFind(L'/');
        dir.DeleteFrom((unsigned)(slash + 1));
      }
      continue;
    }
    const UInt64 rSize = Be32(e + 84), dSize = Be32(e + 88);
    const UInt64 rPack = Be32(e + 92), dPack = Be32(e + 96);
    if (rPack > base + total - pos || dPack > base + total - pos - rPack)
    {
      _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
      break;
    }
    int forks[2];
    UInt64 packs[2] = { rPack, dPack };
    for (unsigned k = 0; k < 2; k++)
    {
      CFork f;
      memset(&f, 0, sizeof(f));
      const unsigned m = k == 0 ? rMethod : dMethod;
      f.Method = (Byte)(m & 0x0F);
      f.Encrypted = (m & 0x80) != 0;
      f.HasCrc = f.Method != kSit_Arsenic;
      f.Crc = Be16(e + (k == 0 ? 100 : 102));
      f.Stream = -1;
      if (f.Encrypted && (k == 0 ? rSize : dSize) != 0)
      {
        // the entry's key ends the fork
        if (packs[k] < 16)
          return S_FALSE;
        packs[k] -= 16;
        RINOK(ReadAt(stream, pos + (k == 0 ? 0 : rPack) + packs[k], f.Key, 16))
        f.Padding = e[k == 0 ? 104 : 105];
        if (packs[k] % 8 != 0 || f.Padding > packs[k])
          return S_FALSE;
        _anyEncrypted = true;
      }
      forks[k] = (int)_forks.Add(f);
    }
    Byte finder[32] = { 0 };
    memcpy(finder, e + 66, 10);
    if (_items.Size() >= kMaxItems)
      return S_FALSE;
    const CFork &df = _forks[(unsigned)forks[1]];
    const CFork &rf = _forks[(unsigned)forks[0]];
    AddFile(path, UString(), hasTime ? &mtime : NULL, finder,
        forks[1], dSize, packs[1], pos + rPack,
        forks[0], rSize, packs[0], pos,
        Sit_MethodName(dSize != 0 || rSize == 0 ? df.Method : rf.Method),
        (dSize != 0 && df.Encrypted) || (rSize != 0 && rf.Encrypted));
    pos += rPack + dPack;
  }
  CByteBuffer comment;
  if (FindResource(_arcRsrc, 0x53697443 /* SitC */, 0, comment))
    _comment = MacName(Text(comment, comment.Size()));
  if (FindResource(_arcRsrc, 0x4D4B6579 /* MKey */, 0, comment) && comment.Size() == 8)
  {
    memcpy(_mkey, comment, 8);
    _hasMKey = true;
  }
  return S_OK;
}

HRESULT CHandler::OpenSit5(IInStream *stream, UInt64 base, UInt64 end)
{
  const UInt64 size = end - base;
  Byte h[100];
  RINOK(ReadAt(stream, base, h, sizeof(h)))
  const unsigned flags = h[83];
  if (h[82] != 5)
    return S_FALSE;
  UInt64 numEntries = Be16(h + 92);
  const UInt64 first = Be32(h + 94);
  UInt64 total = Be32(h + 84);
  if (total > size)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    total = size;
  }
  _phySize = base + total;
  UInt64 pos = base + 100;
  if (flags & 0x10)
    pos += 14;
  UInt32 commentSize = 0;
  Byte b[8];
  if (flags & 0x20)
  {
    RINOK(ReadAt(stream, pos, b, 4))
    commentSize = Be16(b);
    pos += 4;
  }
  if (flags & 0x80)
  {
    RINOK(ReadAt(stream, pos, b, 6))
    if (b[0] != 5)
      return S_FALSE;
    memcpy(_sit5Hash, b + 1, 5);
    pos += 6;
  }
  if (flags & 0x40)
  {
    RINOK(ReadAt(stream, pos, b, 2))
    pos += 2 + (UInt64)Be16(b) * 20;
  }
  if ((flags & 0x20) && commentSize != 0 && pos + commentSize <= end)
  {
    CByteBuffer c(commentSize);
    RINOK(ReadAt(stream, pos, c, commentSize))
    _comment = MacName(Text(c, commentSize));
  }

  std::map<UInt64, UString> dirs;
  pos = base + first;
  for (UInt64 i = 0; i < numEntries; i++)
  {
    if (pos + 48 > end)
    {
      _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
      break;
    }
    const UInt64 offs = pos - base;
    Byte e[48];
    RINOK(ReadAt(stream, pos, e, 48))
    if (Be32(e) != 0xA5A5A5A5)
    {
      _errorFlags |= kpv_ErrorFlags_HeadersError;
      break;
    }
    const unsigned version = e[4];
    const UInt64 headerEnd = pos + Be16(e + 6);
    const unsigned eflags = e[9];
    FILETIME mtime;
    const bool hasTime = MacTime(Be32(e + 14), mtime);
    const UInt64 parent = Be32(e + 26);
    const unsigned nameLen = Be16(e + 30);
    const UInt64 dSize = Be32(e + 34), dPack = Be32(e + 38);
    const UInt32 dCrc = Be16(e + 42);
    const bool isDir = (eflags & 0x40) != 0;
    const bool crypted = (eflags & 0x20) != 0;
    pos += 48;
    unsigned numFiles = 0;
    CFork df;
    memset(&df, 0, sizeof(df));
    df.Stream = -1;
    if (isDir)
    {
      numFiles = Be16(e + 46);
      if (dSize == 0xFFFFFFFF)
      {
        // follows each folder; what it is isn't known
        numEntries++;
        continue;
      }
    }
    else
    {
      df.Method = e[46];
      const unsigned keyLen = e[47];
      // (an empty fork may have a key too, which isn't used)
      if (keyLen != 0)
      {
        if (keyLen != 5 || !crypted)
          return S_FALSE;
        RINOK(ReadAt(stream, pos, df.Key, 5))
        df.Encrypted = dSize != 0;
        pos += 5;
      }
      df.HasCrc = df.Method != kSit_Arsenic;
      df.Crc = dCrc;
    }
    if (pos + nameLen > end)
      return S_FALSE;
    CByteBuffer nameBuf(nameLen);
    RINOK(ReadAt(stream, pos, nameBuf, nameLen))
    pos += nameLen;
    UString comment;
    if (pos < headerEnd)
    {
      RINOK(ReadAt(stream, pos, b, 4))
      const unsigned len = Be16(b);
      pos += 4;
      if (pos + len > end)
        return S_FALSE;
      CByteBuffer c(len);
      RINOK(ReadAt(stream, pos, c, len))
      comment = MacName(Text(c, len));
      pos += len;
    }
    Byte s[50];
    const unsigned secondSize = version == 1 ? 36 : 32;
    if (pos + secondSize > end)
      return S_FALSE;
    RINOK(ReadAt(stream, pos, s, secondSize))
    pos += secondSize;
    Byte finder[32] = { 0 };
    memcpy(finder, s + 4, 10);
    const bool hasRsrc = (Be16(s) & 1) != 0;
    UInt64 rSize = 0, rPack = 0;
    CFork rf;
    memset(&rf, 0, sizeof(rf));
    rf.Stream = -1;
    if (hasRsrc)
    {
      if (pos + 14 > end)
        return S_FALSE;
      RINOK(ReadAt(stream, pos, s, 14))
      pos += 14;
      rSize = Be32(s);
      rPack = Be32(s + 4);
      rf.Crc = Be16(s + 8);
      rf.Method = s[12];
      rf.HasCrc = rf.Method != kSit_Arsenic;
      const unsigned keyLen = s[13];
      if (keyLen != 0)
      {
        if (keyLen != 5 || !crypted)
          return S_FALSE;
        RINOK(ReadAt(stream, pos, rf.Key, 5))
        rf.Encrypted = rSize != 0;
        pos += 5;
      }
    }

    UString path;
    const auto it = dirs.find(parent);
    if (it != dirs.end())
      path = it->second;
    path += MacName(Text(nameBuf, nameLen));
    if (_items.Size() >= kMaxItems)
      return S_FALSE;
    if (isDir)
    {
      UString d = path;
      d.Add_Char('/');
      dirs[offs] = d;
      AddDir(path, hasTime ? &mtime : NULL, comment);
      numEntries += numFiles;
      continue;
    }
    if (rPack > end - pos || dPack > end - pos - rPack)
    {
      _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
      break;
    }
    if (df.Encrypted || rf.Encrypted)
      _anyEncrypted = true;
    const int dIndex = (int)_forks.Add(df);
    const int rIndex = hasRsrc ? (int)_forks.Add(rf) : -1;
    AddFile(path, comment, hasTime ? &mtime : NULL, finder,
        dIndex, dSize, dPack, pos + rPack,
        rIndex, rSize, rPack, pos,
        Sit_MethodName(dSize != 0 || rSize == 0 ? df.Method : rf.Method),
        (dSize != 0 && df.Encrypted) || (rSize != 0 && rf.Encrypted));
    pos += rPack + dPack;
  }
  return S_OK;
}

// ---------- sitx ----------

namespace {

struct CSitxEntry
{
  UInt64 Id, Parent;
  bool IsDir;
  bool Named;
  bool HasTime;
  bool HasFinder;
  bool Visited;
  UString Name, Comment;
  UString Path;
  FILETIME MTime;
  Byte Finder[32];
  CSitxEntry(): Id(0), Parent(0), IsDir(false), Named(false), HasTime(false), HasFinder(false), Visited(false) {}
};

struct CSitxFork
{
  UInt64 Entry, Stream, Index, Length, Type;
};

const char *SitxMethodName(Int64 m)
{
  switch (m)
  {
    case -1: return "Copy";
    case kSitx_Brimstone: return "Brimstone";
    case kSitx_Cyanide: return "Cyanide";
    case kSitx_Darkhorse: return "Darkhorse";
    case kSitx_Deflate: return "Deflate";
    case kSitx_Blend: return "Blend";
    case kSitx_Copy: return "Copy";
    case kSitx_Iron: return "Iron";
    case kSitx_Jpeg: return "JPEG";
    default: return NULL;
  }
}

// a P2 string of the catalog
bool CatString(CIn &in, AString &s)
{
  UInt64 len;
  if (!in.ReadP2(len) || len > in.Rem())
    return false;
  in.Align();
  s.SetFrom((const char *)in.Cur(), (unsigned)len);
  in.SkipBytes((size_t)len);
  return true;
}

UInt64 CatBytes(CIn &in, unsigned n)
{
  UInt64 v = 0;
  for (unsigned i = 0; i < n; i++)
    v = (v << 8) | in.BitsLe(8);
  return v;
}

// the fields of the entries, in order, until one isn't known
bool ParseCatalog(CIn &in, CObjectVector<CSitxEntry> &entries)
{
  FOR_VECTOR (i, entries)
  {
    CSitxEntry &e = entries[i];
    for (;;)
    {
      UInt64 key;
      if (!in.ReadP2(key) || in.Bad())
        return false;
      if (key == 0)
        break;
      AString s;
      switch (key)
      {
        case 1:
          if (!CatString(in, s))
            return false;
          e.Name = MacName(s);
          e.Named = true;
          break;
        case 2:
        {
          const UInt64 t = CatBytes(in, 8);
          if (t != 0)
          {
            e.MTime.dwLowDateTime = (DWORD)t;
            e.MTime.dwHighDateTime = (DWORD)(t >> 32);
            e.HasTime = true;
          }
          break;
        }
        case 3: CatBytes(in, 4); break;
        case 4:
        case 5:
          for (unsigned k = 0; k < 32; k++)
            e.Finder[k] = (Byte)in.BitsLe(8);
          e.HasFinder = true;
          break;
        case 6:
          if (in.BitsLe(8) != 0)
            CatBytes(in, 8);
          CatBytes(in, 4);
          break;
        case 7: { UInt64 v; if (!in.ReadP2(v)) return false; break; }
        case 8: CatBytes(in, 8); break;
        case 9:
          if (!CatString(in, s))
            return false;
          e.Comment = MacName(s);
          break;
        case 10:
        {
          // the name again (Mac made archives)
          UInt64 n;
          if (!in.ReadP2(n) || n > in.Rem())
            return false;
          in.Align();
          for (; n != 0; n--)
            if (!CatString(in, s))
              return false;
          break;
        }
        case 11:
        case 12:
          if (!CatString(in, s))
            return false;
          break;
        default:
          return false;
      }
    }
    in.Align();
  }
  return true;
}

}

// (sitx) the element's data chunks; at the start, aligns
static bool ScanChunks(CBits &bits, UInt64 &start, UInt64 &end)
{
  bits.Align();
  start = bits.BytePos();
  for (;;)
  {
    const UInt64 n = bits.P2();
    if (bits.Bad)
      return false;
    if (n == 0)
      break;
    bits.SkipBytes(n);
  }
  bits.Align();
  end = bits.BytePos();
  return !bits.Bad;
}

// after the chunks: a CRC-32, and what isn't known
static bool ScanTail(CBits &bits, bool &hasCrc, UInt32 &crc)
{
  bits.Align();
  UInt64 n = bits.P2();
  hasCrc = false;
  if (n == 4)
  {
    crc = bits.Be32Aligned();
    hasCrc = true;
    n = bits.P2();
  }
  while (n != 0 && !bits.Bad)
  {
    bits.SkipBytes(n);
    n = bits.P2();
  }
  return !bits.Bad;
}

// the chunks, joined
static bool Dechunk(const Byte *p, size_t size, CByteBuffer &out)
{
  CIn in;
  in.Init(p, size);
  size_t total = 0;
  for (unsigned pass = 0; pass < 2; pass++)
  {
    in.SetPos(0);
    size_t done = 0;
    for (;;)
    {
      UInt64 n;
      if (!in.ReadP2(n) || in.Bad())
        return false;
      if (n == 0)
        break;
      in.Align();
      if (n > in.Rem())
        return false;
      if (pass == 1)
        memcpy((Byte *)out + done, in.Cur(), (size_t)n);
      done += (size_t)n;
      in.SkipBytes((size_t)n);
    }
    if (pass == 0)
    {
      total = done;
      out.Alloc(total);
    }
  }
  return true;
}

HRESULT CHandler::OpenSitx(IInStream *stream, UInt64 base, UInt64 end)
{
  CBits bits;
  bits.Init(stream, end, base + 8);
  CObjectVector<CSitxEntry> entries;
  CObjectVector<CSitxFork> forks;
  std::map<UInt64, unsigned> streamById;
  bool catalogOk = false;
  bool catalogSeen = false;
  for (unsigned numElements = 0; ; numElements++)
  {
    if (numElements > kMaxItems * 4)
      return S_FALSE;
    bits.Bit();
    const UInt64 type = bits.P2();
    Int64 attr[10], alg[6];
    for (unsigned i = 0; i < 10; i++)
      attr[i] = -1;
    for (unsigned i = 0; i < 6; i++)
      alg[i] = -1;
    for (unsigned n = 0; ; n++)
    {
      const UInt64 k = bits.P2();
      if (k == 0 || bits.Bad || n > 64)
        break;
      const UInt64 v = bits.P2();
      if (k <= 10)
        attr[k - 1] = (Int64)v;
    }
    for (unsigned n = 0; ; n++)
    {
      const UInt64 k = bits.P2();
      if (k == 0 || bits.Bad || n > 64)
        break;
      const UInt64 v = bits.P2();
      if (k <= 6)
        alg[k - 1] = (Int64)v;
      if (k == 4)
        bits.P2();
    }
    if (bits.Bad)
    {
      _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
      break;
    }
    if (type == 0)
      break;
    switch (type)
    {
      case 1:   // data
      case 5:   // the catalog
      {
        CStream s;
        if (!ScanChunks(bits, s.Start, s.End) || !ScanTail(bits, s.HasCrc, s.Crc))
        {
          _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
          break;
        }
        s.Size = attr[4] < 0 ? 0 : (UInt64)attr[4];
        s.Method = alg[0];
        s.Check = alg[1];
        s.Filter = alg[2];
        s.Crypt = alg[3];
        if (type == 5)
        {
          catalogSeen = true;
          if (s.Crypt >= 0)
          {
            _error = "The names of the files are encrypted";
            break;
          }
          if (s.End - s.Start > ((UInt64)1 << 28) || s.Size > ((UInt64)1 << 28))
            break;
          CByteBuffer packed((size_t)(s.End - s.Start)), joined, cat((size_t)s.Size);
          RINOK(ReadAt(stream, s.Start, packed, packed.Size()))
          if (!Dechunk(packed, packed.Size(), joined)
              || Sitx_Decode(s.Method, s.Filter, joined, joined.Size(), cat, cat.Size()) != S_OK)
          {
            _errorFlags |= kpv_ErrorFlags_HeadersError;
            break;
          }
          CIn in;
          in.Init(cat, cat.Size());
          catalogOk = ParseCatalog(in, entries);
          if (!catalogOk)
            _warning = "Some of the files' details couldn't be read";
          break;
        }
        // a stream's id is its first attribute
        if (attr[0] < 0)
          break;
        if (_streams.Size() >= kMaxItems)
          return S_FALSE;
        streamById[(UInt64)attr[0]] = _streams.Add(s);
        break;
      }
      case 2:   // file
      case 4:   // folder
      {
        if (entries.Size() >= kMaxItems)
          return S_FALSE;
        CSitxEntry &e = entries.AddNew();
        e.Id = attr[0] < 0 ? 0 : (UInt64)attr[0];
        e.Parent = attr[1] < 0 ? 0 : (UInt64)attr[1];
        e.IsDir = type == 4;
        break;
      }
      case 3:   // fork
      {
        CSitxFork f;
        f.Entry = (UInt64)attr[1];
        f.Stream = (UInt64)attr[2];
        f.Index = (UInt64)attr[3];
        f.Length = attr[4] < 0 ? 0 : (UInt64)attr[4];
        f.Type = bits.P2();
        if (forks.Size() >= kMaxItems * 2)
          return S_FALSE;
        forks.Add(f);
        break;
      }
      case 6:   // clue
        bits.SkipBytes(attr[4] < 0 ? 0 : (UInt64)attr[4]);
        break;
      case 7:   // root
        bits.P2();
        break;
      case 8:
      case 9:
        break;
      default:
      {
        UInt64 a, b;
        bool c;
        UInt32 crc;
        if (type < 10 || !ScanChunks(bits, a, b) || !ScanTail(bits, c, crc))
          _errorFlags |= kpv_ErrorFlags_HeadersError;
        break;
      }
    }
    if (_errorFlags != 0 || bits.Res() != S_OK)
      break;
    bits.Align();
  }
  RINOK(bits.Res())
  _phySize = MyMin(bits.BytePos(), end);
  if (!catalogSeen && entries.IsEmpty())
  {
    // with recovery data, every 1029 bytes start with B3 B1
    Byte b[2];
    for (UInt64 pos = base + 1040; pos < base + 1060 && pos + 2 <= end; pos++)
    {
      RINOK(ReadAt(stream, pos, b, 2))
      if (b[0] == 0xB3 && b[1] == 0xB1)
      {
        RINOK(ReadAt(stream, pos + 1029, b, 2))
        if (b[0] == 0xB3 && b[1] == 0xB1)
        {
          _phySize = end;
          _errorFlags = 0;
          _error = "StuffIt X archives with recovery data are not supported";
          return S_OK;
        }
      }
    }
    return S_FALSE;
  }

  // the paths
  std::map<UInt64, unsigned> byId;
  FOR_VECTOR (i, entries)
    byId[entries[i].Id] = i;
  FOR_VECTOR (i, entries)
  {
    CSitxEntry &e = entries[i];
    if (!e.Named)
    {
      char s[32];
      snprintf(s, sizeof(s), "[%u]", (unsigned)e.Id);
      e.Name = s;
    }
  }
  FOR_VECTOR (i, entries)
  {
    // up to a folder whose path is known, then down again
    CUIntVector chain;
    unsigned k = i;
    while (!entries[k].Visited && chain.Size() < 1000)
    {
      entries[k].Visited = true;
      chain.Add(k);
      const auto it = byId.find(entries[k].Parent);
      if (entries[k].Parent == 0 || it == byId.end() || it->second == k)
        break;
      k = it->second;
    }
    for (unsigned j = chain.Size(); j != 0;)
    {
      CSitxEntry &e = entries[chain[--j]];
      const auto it = byId.find(e.Parent);
      if (e.Parent != 0 && it != byId.end() && it->second != chain[j] && !entries[it->second].Path.IsEmpty())
      {
        e.Path = entries[it->second].Path;
        e.Path.Add_Char('/');
      }
      e.Path += e.Name;
    }
  }

  // the forks of each stream, in order
  std::map<UInt64, CRecordVector<unsigned> > byStream;
  FOR_VECTOR (i, forks)
    byStream[forks[i].Stream].Add(i);
  // by entry id: the data and the resource fork, and their lengths
  std::map<UInt64, CRecordVector<int> > forksOfEntry;
  std::map<UInt64, CRecordVector<UInt64> > lengthsOfEntry;
  for (auto &sf: byStream)
  {
    CRecordVector<unsigned> &list = sf.second;
    // by index; several files may have the same fork
    for (unsigned a = 1; a < list.Size(); a++)
      for (unsigned b = a; b > 0 && forks[list[b]].Index < forks[list[b - 1]].Index; b--)
      {
        const unsigned t = list[b]; list[b] = list[b - 1]; list[b - 1] = t;
      }
    const auto st = streamById.find(sf.first);
    const int streamIndex = st == streamById.end() ? -1 : (int)st->second;
    UInt64 total = 0, last = (UInt64)-1;
    FOR_VECTOR (k, list)
    {
      const CSitxFork &f = forks[list[k]];
      if (f.Index != last)
        total += f.Length;
      last = f.Index;
    }
    if (streamIndex >= 0)
    {
      CStream &s = _streams[(unsigned)streamIndex];
      if (s.Size == 0 || s.Size < total)
        s.Size = total;
    }
    UInt64 pos = 0;
    last = (UInt64)-1;
    UInt64 lastPos = 0;
    FOR_VECTOR (k, list)
    {
      const CSitxFork &f = forks[list[k]];
      if (f.Index == last)
        pos = lastPos;
      lastPos = pos;
      last = f.Index;
      if (f.Type <= 1)
      {
        CFork fork;
        memset(&fork, 0, sizeof(fork));
        fork.Stream = streamIndex;
        fork.StreamPos = pos;
        if (streamIndex >= 0 && _streams[(unsigned)streamIndex].Crypt >= 0)
        {
          fork.Encrypted = true;
          _anyEncrypted = true;
        }
        const int index = (int)_forks.Add(fork);
        CRecordVector<int> &ef = forksOfEntry[f.Entry];
        CRecordVector<UInt64> &el = lengthsOfEntry[f.Entry];
        while (ef.Size() < 2)
        {
          ef.Add(-1);
          el.Add(0);
        }
        if (ef[(unsigned)f.Type] < 0)
        {
          ef[(unsigned)f.Type] = index;
          el[(unsigned)f.Type] = f.Length;
        }
      }
      pos += f.Length;
    }
  }

  FOR_VECTOR (i, entries)
  {
    const CSitxEntry &e = entries[i];
    const FILETIME *mtime = e.HasTime ? &e.MTime : NULL;
    if (_items.Size() >= kMaxItems)
      return S_FALSE;
    if (e.IsDir)
    {
      AddDir(e.Path, mtime, e.Comment);
      continue;
    }
    int ff[2] = { -1, -1 };
    UInt64 sizes[2] = { 0, 0 }, packs[2] = { 0, 0 }, poss[2] = { 0, 0 };
    const auto it = forksOfEntry.find(e.Id);
    const char *method = NULL;
    bool encrypted = false;
    if (it != forksOfEntry.end())
      for (unsigned k = 0; k < 2; k++)
      {
        ff[k] = it->second[k];
        if (ff[k] < 0)
          continue;
        const CFork &f = _forks[(unsigned)ff[k]];
        sizes[k] = lengthsOfEntry[e.Id][k];
        if (f.Stream >= 0)
        {
          const CStream &s = _streams[(unsigned)f.Stream];
          poss[k] = s.Start;
          packs[k] = s.End - s.Start;
          if (k == 0 || !method)
            method = SitxMethodName(s.Method);
          if (f.Encrypted)
            encrypted = true;
        }
      }
    Byte finder[32] = { 0 };
    if (e.HasFinder)
      memcpy(finder, e.Finder, 32);
    AddFile(e.Path, e.Comment, mtime, finder,
        ff[0], sizes[0], packs[0], poss[0],
        ff[1], sizes[1], packs[1], poss[1],
        method, encrypted);
  }
  return S_OK;
}

// ---------- opening ----------

static bool IsSit(const Byte *p)
{
  if (Be32(p + 10) != 0x724C6175)   // rLau
    return false;
  if (Be32(p) == 0x53495421)        // SIT!
    return true;
  // installers: ST46, STin ...
  return p[0] == 'S' && p[1] == 'T'
      && ((p[2] == 'i' && (p[3] == 'n' || (p[3] >= '0' && p[3] <= '9')))
        || (p[2] >= '0' && p[2] <= '9' && p[3] >= '0' && p[3] <= '9'));
}

static bool IsSit5(const Byte *p)
{
  static const char k_Text[] = "StuffIt (c)1997-\xFF\xFF\xFF\xFF Aladdin Systems, Inc., http://www.aladdinsys.com/StuffIt/\x0d\x0a";
  for (unsigned i = 0; k_Text[i] != 0; i++)
    if ((Byte)k_Text[i] != 0xFF && p[i] != (Byte)k_Text[i])
      return false;
  return true;
}

static bool IsSitx(const Byte *p)
{
  return memcmp(p, "StuffIt!", 8) == 0;
}

// which it is: 0, 1, 2 (EKind) or -1
static int KindAt(const Byte *p, size_t size)
{
  if (size >= 22 && IsSit(p))
    return kKind_Sit;
  if (size >= 100 && IsSit5(p))
    return kKind_Sit5;
  if (size >= 10 && IsSitx(p))
    return kKind_Sitx;
  return -1;
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *callback)
{
  Close2();
  // the opener gives the whole file, at where it found the signature
  UInt64 start, fileSize;
  RINOK(InStream_GetPos(stream, start))
  RINOK(GetStreamSize(stream, fileSize))
  const size_t kHead = 1 << 12;
  Byte head[kHead];
  const size_t headSize = (size_t)MyMin(fileSize, (UInt64)kHead);
  RINOK(ReadAt(stream, 0, head, headSize))
  UInt64 base = 0, end = fileSize;
  int kind = KindAt(head, headSize);
  if (start != 0)
  {
    Byte p[100];
    const size_t n = (size_t)MyMin(fileSize - MyMin(fileSize, start), (UInt64)sizeof(p));
    RINOK(ReadAt(stream, start, p, n))
    kind = KindAt(p, n);
    if (kind < 0)
      return S_FALSE;
    base = start;
  }
  // in MacBinary or AppleSingle: then the archive's resource fork is there
  if ((kind < 0 || base == 128) && headSize >= 128)
  {
    // MacBinary: the data fork at 128, then the resource fork
    const Byte *p = head;
    const UInt64 dataLen = Be32(p + 83), rsrcLen = Be32(p + 87);
    if (p[0] == 0 && p[1] >= 1 && p[1] <= 63 && p[74] == 0 && p[82] == 0
        && 128 + dataLen <= fileSize)
    {
      const int k = KindAt(p + 128, headSize - 128);
      if (k >= 0 && (kind < 0 || base == 128))
      {
        kind = k;
        base = 128;
        end = 128 + dataLen;
        const UInt64 rsrcPos = 128 + ((dataLen + 127) & ~(UInt64)127);
        if (rsrcLen != 0 && rsrcLen <= (1 << 24) && rsrcPos + rsrcLen <= fileSize)
        {
          _arcRsrc.Alloc((size_t)rsrcLen);
          RINOK(ReadAt(stream, rsrcPos, _arcRsrc, (size_t)rsrcLen))
        }
      }
    }
  }
  if (_arcRsrc.Size() == 0 && (kind < 0 || base != 0))
  {
    // AppleSingle
    UInt64 off, len;
    if (AppleFork(head, headSize, 1, off, len) && Be32(head) == 0x00051600 && off + len <= fileSize
        && (kind < 0 || off == base))
    {
      Byte p[100];
      const size_t n = (size_t)MyMin(len, (UInt64)sizeof(p));
      RINOK(ReadAt(stream, off, p, n))
      kind = KindAt(p, n);
      if (kind >= 0)
      {
        base = off;
        end = off + len;
        UInt64 roff, rlen;
        if (AppleFork(head, headSize, 2, roff, rlen) && rlen <= (1 << 24) && roff + rlen <= fileSize)
        {
          _arcRsrc.Alloc((size_t)rlen);
          RINOK(ReadAt(stream, roff, _arcRsrc, (size_t)rlen))
        }
      }
    }
  }
  if (kind < 0 && start == 0 && headSize >= 64 && head[0] == 'M' && head[1] == 'Z')
  {
    // self-extracting for Windows: the archive follows the program
    const size_t kSearch = 1 << 20;
    const size_t n = (size_t)MyMin(fileSize, (UInt64)(16 << 20));
    CByteBuffer buf(kSearch + 128);
    for (size_t from = 0; from < n && kind < 0; from += kSearch)
    {
      const size_t len = MyMin(n - from, kSearch + 128);
      RINOK(ReadAt(stream, from, buf, len))
      for (size_t i = 1; i + 100 <= len && i < kSearch; i++)
        if (buf[i] == 'S' && (kind = KindAt(buf + i, len - i)) >= 0)
        {
          // StuffIt 5's text is in the program too
          if (kind == kKind_Sit5 && buf[i + 82] != 5)
          {
            kind = -1;
            continue;
          }
          base = from + i;
          break;
        }
    }
  }
  if (kind < 0)
    return S_FALSE;
  _kind = (EKind)kind;

  // or beside it: ._name (AppleDouble), as macOS and netatalk keep it
  if (_arcRsrc.Size() == 0 && kind == kKind_Sit)
  {
    const UString name = GetArcName(callback);
    for (unsigned k = 0; k < 2 && !name.IsEmpty() && _arcRsrc.Size() == 0; k++)
    {
      UString other = k == 0 ? UString(L"._") + name : name + L".rsrc";
      CMyComPtr<IInStream> s;
      RINOK(OpenSiblingFile(callback, other, s))
      UInt64 size;
      if (!s || GetStreamSize(s, size) != S_OK || size > (1 << 24))
        continue;
      CByteBuffer ad((size_t)size);
      UInt64 off, len;
      if (ReadAt(s, 0, ad, ad.Size()) == S_OK && AppleFork(ad, ad.Size(), 2, off, len)
          && off <= size && len <= size - off)
        _arcRsrc.CopyFrom((const Byte *)ad + off, (size_t)len);
    }
  }

  switch (_kind)
  {
    case kKind_Sit: RINOK(OpenSit(stream, base, end)) break;
    case kKind_Sit5: RINOK(OpenSit5(stream, base, end)) break;
    default: RINOK(OpenSitx(stream, base, end)) break;
  }
  if (_items.IsEmpty() && _errorFlags != 0 && _error.IsEmpty())
    return S_FALSE;
  return S_OK;
}

// ---------- passwords ----------

bool CHandler::CheckPassword()
{
  if (!_passwordSet)
    return false;
  if (_keyMade)
    return _keyOk;
  _keyMade = true;
  const AString pw = ToMacRoman(_password);
  if (_kind == kKind_Sit)
    _keyOk = _hasMKey && SitArchiveKey(pw, _mkey, _arcKey, _arcIv);
  else if (_kind == kKind_Sit5)
  {
    Md5_5((const Byte *)pw.Ptr(), pw.Len(), _arcKey);
    Byte hash[5];
    Md5_5(_arcKey, 5, hash);
    _keyOk = memcmp(hash, _sit5Hash, 5) == 0;
  }
  return _keyOk;
}

HRESULT CHandler::BeforeExtract(const UInt32 *indices, UInt32 numItems, IArchiveExtractCallback *callback)
{
  if (!_anyEncrypted || _passwordSet || _askedPassword || _kind == kKind_Sitx)
    return S_OK;
  bool need = false;
  for (UInt32 i = 0; i < numItems && !need; i++)
    need = _items[indices ? indices[i] : i].Encrypted;
  if (!need)
    return S_OK;
  _askedPassword = true;
  UString pw;
  const HRESULT res = AskPassword(callback, pw);
  if (res == S_OK)
  {
    _password = pw;
    _passwordSet = true;
    _keyMade = false;
  }
  return res == S_FALSE ? S_OK : res;
}

HRESULT CHandler::LoadPieces(unsigned index)
{
  const CItem &item = _items[index];
  if (!item.Encrypted)
    return S_OK;
  if (_kind == kKind_Sitx)
    return k_Hr_Unsupported;
  if (_kind == kKind_Sit && !_hasMKey)
    return k_Hr_Unsupported;
  if (!_passwordSet)
    // the opener extracts it instead, which asks
    return _askedPassword ? k_Hr_WrongPassword : k_Hr_Unsupported;
  return CheckPassword() ? S_OK : k_Hr_WrongPassword;
}

// ---------- decoding ----------

HRESULT CHandler::DecodeStream(int index, CByteBuffer &packed, Byte *dest, UInt64 pos, size_t size)
{
  if (index < 0)
    return k_Hr_DataError;
  const CStream &s = _streams[(unsigned)index];
  if (s.Crypt >= 0)
    return k_Hr_Unsupported;
  if (pos > s.Size || size > s.Size - pos || s.Size > ((UInt64)1 << 32))
    return k_Hr_DataError;
  std::lock_guard<std::mutex> lock(_cacheLock);
  if (_cachedStream != index)
  {
    _cachedStream = -1;
    _cached.Free();
    CByteBuffer joined;
    if (!Dechunk(packed, packed.Size(), joined))
      return k_Hr_DataError;
    packed.Free();
    _cached.Alloc((size_t)s.Size);
    HRESULT res = Sitx_Decode(s.Method, s.Filter, joined, joined.Size(), _cached, _cached.Size());
    if (res == S_OK && s.HasCrc && s.Check == 0 && CrcCalc(_cached, _cached.Size()) != s.Crc)
      res = S_FALSE;
    if (res != S_OK)
    {
      _cached.Free();
      return res == E_NOTIMPL ? k_Hr_Unsupported : res == E_OUTOFMEMORY ? res : k_Hr_DataError;
    }
    _cachedStream = index;
  }
  if (size != 0)
    memcpy(dest, (const Byte *)_cached + pos, size);
  return S_OK;
}

HRESULT CHandler::DecodePiece(const CItem &, const CPiece &piece, CByteBuffer &packed, Byte *dest)
{
  if (piece.Method != kMethod_Custom)
    return CHandlerBase::DecodeMethod(piece.Method, piece.Aux, packed, packed.Size(), dest, (size_t)piece.Size);
  const CFork &f = _forks[(unsigned)piece.Aux];
  if (_kind == kKind_Sitx)
    return DecodeStream(f.Stream, packed, dest, f.StreamPos, (size_t)piece.Size);
  size_t packSize = packed.Size();
  if (f.Encrypted)
  {
    if (!CheckPassword())
      return k_Hr_WrongPassword;
    if (_kind == kKind_Sit)
    {
      SitDecrypt(_arcKey, _arcIv, f.Key, packed, packSize);
      packSize -= f.Padding;
    }
    else
    {
      Byte key[10];
      memcpy(key, _arcKey, 5);
      memcpy(key + 5, f.Key, 5);
      Rc4(key, 10, packed, packSize);
    }
  }
  const HRESULT res = Sit_Decode(f.Method, packed, packSize, dest, (size_t)piece.Size);
  if (res == E_NOTIMPL)
    return k_Hr_Unsupported;
  if (res != S_OK)
    return res == E_OUTOFMEMORY ? res : (f.Encrypted ? k_Hr_WrongPassword : k_Hr_DataError);
  if (f.HasCrc && Crc16Update(0, dest, (size_t)piece.Size) != f.Crc)
    return f.Encrypted ? k_Hr_WrongPassword : k_Hr_DataError;
  return S_OK;
}

static const Byte k_Signature[] =
{
  4, 'S', 'I', 'T', '!',
  16, 'S', 't', 'u', 'f', 'f', 'I', 't', ' ', '(', 'c', ')', '1', '9', '9', '7', '-',
  8, 'S', 't', 'u', 'f', 'f', 'I', 't', '!'
};

REGISTER_ARC_I(
  "StuffIt", "sit sitx sea", NULL, 0x96,
  k_Signature,
  0,
  NArcInfoFlags::kMultiSignature | NArcInfoFlags::kFindSignature | NArcInfoFlags::kUseGlobalOffset,
  NULL)

}}
