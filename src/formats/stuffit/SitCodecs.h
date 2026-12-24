// SitCodecs.h -- 7zfm-qt: the compression methods of StuffIt (.sit) and
// StuffIt X (.sitx), decoding only.
//
// After XADMaster (The Unarchiver) and, for methods 8 and 14, libxad.
// Copyright (c) 2017-present, MacPaw Way Ltd. All rights reserved.
// GNU Lesser General Public License 2.1 or later: see LICENSE.xadmaster.

#ifndef Z7QT_SIT_CODECS_H
#define Z7QT_SIT_CODECS_H

#include "Common/MyBuffer.h"
#include "Common/MyTypes.h"
#include "Common/MyWindows.h"

#include <string.h>

namespace NArchive {
namespace NStuffIt {

// The packed bytes, read as bytes or bits. Past the end it reads zeros: a
// range coder looks a few bytes ahead, but one that goes further has gone
// wrong (Bad).
class CIn
{
  const Byte *_p;
  size_t _size;
  UInt64 _bit;    // position, in bits
public:
  void Init(const Byte *p, size_t size) { _p = p; _size = size; _bit = 0; }

  size_t Pos() const { return (size_t)((_bit + 7) >> 3); }
  void SetPos(size_t pos) { _bit = (UInt64)pos << 3; }
  size_t Rem() const { const size_t pos = Pos(); return pos < _size ? _size - pos : 0; }
  bool AtEnd() const { return (_bit >> 3) >= _size; }
  bool Bad() const { return (_bit >> 3) > (UInt64)_size + 16; }
  const Byte *Cur() const { return _p + Pos(); }

  void Align() { _bit = (_bit + 7) & ~(UInt64)7; }
  void SkipBits(unsigned n) { _bit += n; }
  void SkipBytes(size_t n) { Align(); _bit += (UInt64)n << 3; }

  Byte ReadByte()
  {
    const size_t pos = Pos();
    _bit = ((UInt64)pos + 1) << 3;
    return pos < _size ? _p[pos] : 0;
  }
  UInt32 ReadBe32()
  {
    UInt32 v = 0;
    for (unsigned i = 0; i < 4; i++)
      v = (v << 8) | ReadByte();
    return v;
  }

  // (n) <= 25; low bit first
  UInt32 PeekLe(unsigned n) const
  {
    const size_t pos = (size_t)(_bit >> 3);
    UInt32 v = 0;
    for (unsigned i = 0; i < 4 && pos + i < _size; i++)
      v |= (UInt32)_p[pos + i] << (8 * i);
    return (v >> (_bit & 7)) & (((UInt32)1 << n) - 1);
  }
  UInt32 BitsLe(unsigned n) { const UInt32 v = PeekLe(n); _bit += n; return v; }

  // (n) from 1 to 25; high bit first
  UInt32 PeekBe(unsigned n) const
  {
    const size_t pos = (size_t)(_bit >> 3);
    UInt32 v = 0;
    for (unsigned i = 0; i < 4; i++)
      v = (v << 8) | (pos + i < _size ? _p[pos + i] : 0);
    return (v << (_bit & 7)) >> (32 - n);
  }
  UInt32 BitsBe(unsigned n) { const UInt32 v = PeekBe(n); _bit += n; return v; }

  // StuffIt X's numbers: low bit first, as many one bits as a unary count
  // says. False if it doesn't fit
  bool ReadP2(UInt64 &v);
};

// The unpacked bytes: filled up to Size, or less if the stream ends first
struct COut
{
  Byte *Data;
  size_t Pos;
  size_t Size;

  void Init(Byte *data, size_t size) { Data = data; Pos = 0; Size = size; }
  bool Full() const { return Pos >= Size; }
  size_t Rem() const { return Size - Pos; }
  void Put(Byte b) { Data[Pos++] = b; }
  // a match; what is before the start is zeros. False if (offset) is 0
  void Match(UInt32 offset, UInt32 len)
  {
    size_t n = len < Rem() ? len : Rem();
    for (; n != 0; n--)
    {
      Data[Pos] = offset <= Pos ? Data[Pos - offset] : 0;
      Pos++;
    }
  }
};

// A canonical prefix code, read a bit at a time from the code's top
class CPrefixCode
{
  enum { kNumFastBits = 9, kMaxLen = 32, kMaxSyms = 400 };
  UInt32 _first[kMaxLen + 1];
  UInt16 _count[kMaxLen + 1];
  UInt16 _start[kMaxLen + 1];
  UInt16 _syms[kMaxSyms];
  UInt16 _fast[1 << kNumFastBits];    // low bit first: symbol << 4 | length; 0: longer
  unsigned _maxLen;
public:
  // lengths that are 0 or over 32 mean the symbol has no code. False if
  // there are more codes than fit
  bool Build(const Int32 *lens, unsigned num);
  bool Build(const Byte *lens, unsigned num);
  int DecodeLe(CIn &in) const;        // -1: no such code
  int DecodeBe(CIn &in) const;
};

// ---- StuffIt ----

enum
{
  kSit_Copy = 0,
  kSit_Rle = 1,
  kSit_Lzw = 2,
  kSit_Huffman = 3,
  kSit_Lzah = 5,
  kSit_FixedHuffman = 6,    // not supported: none has been seen
  kSit_Mw = 8,
  kSit_LzHuffman = 13,
  kSit_Installer = 14,
  kSit_Arsenic = 15
};

const char *Sit_MethodName(unsigned method);
// (dest) is filled: S_OK, S_FALSE if the data is damaged (kSit_Arsenic also
// checks its CRC), E_NOTIMPL, E_OUTOFMEMORY
HRESULT Sit_Decode(unsigned method, const Byte *src, size_t srcSize, Byte *dest, size_t destSize);

// ---- StuffIt X ----

enum
{
  kSitx_Brimstone = 0,      // PPMd variant G, changed
  kSitx_Cyanide = 1,        // BWT
  kSitx_Darkhorse = 2,      // LZSS with a range coder
  kSitx_Deflate = 3,        // changed
  kSitx_Blend = 4,          // blocks of the others
  kSitx_Copy = 5,           // stored, under RC4 with a key it gives
  kSitx_Iron = 6,           // BWT or ST4
  kSitx_Jpeg = 7            // not supported
};

enum
{
  kSitxFilter_English = 0,
  kSitxFilter_X86 = 2
};

// (method) and (filter) may be -1: none. As Sit_Decode
HRESULT Sitx_Decode(Int64 method, Int64 filter, const Byte *src, size_t srcSize, Byte *dest, size_t destSize);

}}

#endif
