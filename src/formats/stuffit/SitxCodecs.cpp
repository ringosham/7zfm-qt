// SitxCodecs.cpp -- 7zfm-qt: the compression methods of StuffIt X (.sitx).
//
// After XADMaster (The Unarchiver), as is SitxEnglish.ppmd, StuffIt's list
// of 100366 English words (PPMd variant I, order 16, 16 MB).
// Copyright (c) 2017-present, MacPaw Way Ltd. All rights reserved.
// GNU Lesser General Public License 2.1 or later: see LICENSE.xadmaster.
//
// The names are StuffIt's: Brimstone is PPMd (variant G, changed), Cyanide
// and Iron are block sorting, Darkhorse is LZSS, all with range coders;
// Blend is a sequence of the others. A filter may follow: English replaces
// words by their number in the list, x86 makes call targets absolute.

#include "SitCodecs.h"

#include "C/7zCrc.h"
#include "C/Alloc.h"
#include "C/Ppmd8.h"

#include <initializer_list>
#include <stdlib.h>

namespace NArchive {
namespace NStuffIt {

namespace {

// ---------- range coder ----------

struct CRange
{
  UInt32 Low, Code, Range, Bottom;
  bool UseLow;
  bool Error;
  CIn *In;

  void Init(CIn &in, bool useLow, UInt32 bottom)
  {
    In = &in;
    Low = 0;
    Range = 0xFFFFFFFF;
    UseLow = useLow;
    Bottom = bottom;
    Error = false;
    Code = in.ReadBe32();
  }
  // damaged data can end in a range of nothing, which must not be waited out
  void Fail() { Error = true; Low = 0; Range = 0xFFFFFFFF; }

  void Normalize()
  {
    if (Range == 0)
      Fail();
    for (;;)
    {
      if ((Low ^ (Low + Range)) >= 0x1000000)
      {
        if (Range >= Bottom)
          break;
        Range = (0 - Low) & (Bottom - 1);
        if (Range == 0)
          Fail();
      }
      Code = (Code << 8) | In->ReadByte();
      Range <<= 8;
      Low <<= 8;
      if (Range == 0 || In->Bad())
      {
        Fail();
        break;
      }
    }
  }
  UInt32 Count(UInt32 scale)
  {
    if (scale == 0 || scale > Range)
    {
      Fail();
      Range = 1;
      return 0;
    }
    Range /= scale;
    return (Code - Low) / Range;
  }
  void Remove(UInt32 low, UInt32 high)
  {
    if (UseLow)
      Low += Range * low;
    else
      Code -= Range * low;
    Range *= high - low;
    Normalize();
  }
  unsigned Symbol(const UInt32 *freqs, unsigned num)
  {
    UInt32 total = 0;
    for (unsigned i = 0; i < num; i++)
      total += freqs[i];
    const UInt32 count = Count(total);
    UInt32 low = 0;
    unsigned n = 0;
    while (n < num - 1 && low + freqs[n] <= count)
      low += freqs[n++];
    Remove(low, low + freqs[n]);
    return n;
  }
  unsigned Bit()
  {
    const unsigned bit = Count(2) == 0 ? 0 : 1;
    Remove(bit, bit + 1);
    return bit;
  }
  // (weight) of (size) for a 0
  unsigned WeightedBit(UInt32 weight, UInt32 size)
  {
    if (Count(size) < weight)
    {
      Remove(0, weight);
      return 0;
    }
    Remove(weight, size);
    return 1;
  }
  unsigned WeightedBit2(UInt32 weight, unsigned shift)
  {
    const UInt32 threshold = (Range >> shift) * weight;
    unsigned bit = 0;
    if (Code < threshold)
      Range = threshold;
    else
    {
      bit = 1;
      Range -= threshold;
      Code -= threshold;
    }
    Normalize();
    return bit;
  }
};

// ---------- Brimstone: PPMd variant G, with an allocator of its own ----------

#pragma pack(push, 1)
struct CPpmState
{
  Byte Symbol, Freq;
  UInt32 Successor;     // a context
};
struct CPpmContext
{
  Byte Last;            // its number of states - 1
  Byte Flags;           // 1: not a context yet, only the symbol after it
  union
  {
    struct { UInt16 SummFreq; UInt32 States; } M;
    CPpmState One;      // if it has one state
  } U;
  UInt32 Suffix;
};
#pragma pack(pop)

struct CSee
{
  UInt16 Summ;
  Byte Shift, Count;
  unsigned Mean()
  {
    unsigned v = Summ >> Shift;
    Summ = (UInt16)(Summ - v);
    v &= 0x3FF;
    return v == 0 ? 1 : v;
  }
  void Update()
  {
    if (Shift >= 7)
      return;
    if (--Count == 0)
    {
      Summ = (UInt16)(Summ * 2);
      Count = (Byte)(3 << Shift);
      Shift++;
    }
  }
};

class CBrimstone
{
  enum
  {
    kUnitSize = sizeof(CPpmContext),
    kNumIndexes = 38,
    kMaxFreq = 124,
    kMaxOrder = 255
  };
  // memory: refs are offsets into _mem, 0 being none
  Byte *_mem;
  UInt32 _memSize;
  UInt32 _lowUnit, _highUnit;
  UInt32 _freeList[kNumIndexes];
  Byte _index2Units[kNumIndexes];
  Byte _units2Index[128];

  CRange _rc;
  UInt32 _scale;
  CPpmState *_found;
  CPpmContext *_min, *_med, *_max;
  unsigned _maxOrder;
  int _orderFall;
  unsigned _initEsc;
  Byte _charMask[256];
  Byte _lastMask, _escCount, _prevSuccess;
  bool _error;
  CSee _see[43][8], _dummySee;
  Byte _ns2BsIndx[256], _ns2Indx[256];
  UInt16 _binSumm[128][16];

  template <class T> T *Ptr(UInt32 ref) const { return ref == 0 ? NULL : (T *)(void *)(_mem + ref); }
  CPpmContext *Ctx(UInt32 ref) const { return Ptr<CPpmContext>(ref); }
  UInt32 Ref(const void *p) const { return p ? (UInt32)((const Byte *)p - _mem) : 0; }
  CPpmState *States(const CPpmContext *c) const { return Ptr<CPpmState>(c->U.M.States); }
  static unsigned NumStates(const CPpmContext *c) { return c->Flags != 0 ? 0 : (unsigned)c->Last + 1; }

  // allocator
  unsigned Bytes(unsigned index) const { return kUnitSize * _index2Units[index]; }
  void Insert(UInt32 ref, unsigned index)
  {
    memcpy(_mem + ref, &_freeList[index], 4);
    _freeList[index] = ref;
  }
  UInt32 Take(unsigned index)
  {
    const UInt32 ref = _freeList[index];
    memcpy(&_freeList[index], _mem + ref, 4);
    return ref;
  }
  void Split(UInt32 ref, unsigned oldIndex, unsigned newIndex)
  {
    ref += Bytes(newIndex);
    unsigned diff = (unsigned)_index2Units[oldIndex] - _index2Units[newIndex];
    const unsigned i = _units2Index[diff - 1];
    if (_index2Units[i] != diff)
    {
      Insert(ref, i - 1);
      ref += Bytes(i - 1);
      diff -= _index2Units[i - 1];
    }
    Insert(ref, _units2Index[diff - 1]);
  }
  UInt32 AllocUnits(unsigned num);
  UInt32 AllocContext()
  {
    if (_highUnit > _lowUnit)
      return _highUnit -= kUnitSize;
    return AllocUnits(1);
  }
  UInt32 Expand(UInt32 ref, unsigned oldNum);
  UInt32 Shrink(UInt32 ref, unsigned oldNum, unsigned newNum);

  bool Restart();
  CPpmContext *NewContext();
  CPpmContext *NewChild(CPpmContext *suffix, CPpmState *suffixState, const CPpmState *first);
  void UpdateModel();
  bool MakeRoot(unsigned skipCount, CPpmState *state);
  CPpmState *Find(CPpmContext *c, Byte symbol);
  void DecodeBin(CPpmContext *c);
  void Decode1(CPpmContext *c);
  void Decode2(CPpmContext *c);
  void Rescale(CPpmContext *c);
public:
  CBrimstone(): _mem(NULL) {}
  ~CBrimstone() { free(_mem); }
  HRESULT Init(CIn &in, unsigned memBits, unsigned order);
  int NextByte();     // -1: the end; -2: damaged
};

HRESULT CBrimstone::Init(CIn &in, unsigned memBits, unsigned order)
{
  if (memBits > 30 || memBits < 12 || order == 0 || order > kMaxOrder)
    return S_FALSE;
  _memSize = (UInt32)1 << memBits;
  // (offset 0 is no ref)
  _mem = (Byte *)malloc((size_t)_memSize + kUnitSize);
  if (!_mem)
    return E_OUTOFMEMORY;
  for (unsigned i = 0; i < 4; i++)
  {
    _index2Units[i] = (Byte)(1 + i);
    _index2Units[4 + i] = (Byte)(6 + i * 2);
    _index2Units[8 + i] = (Byte)(15 + i * 3);
  }
  for (unsigned i = 0; i < 26; i++)
    _index2Units[12 + i] = (Byte)(28 + i * 4);
  for (unsigned k = 0, i = 0; k < 128; k++)
  {
    if (_index2Units[i] < k + 1)
      i++;
    _units2Index[k] = (Byte)i;
  }

  _maxOrder = order;
  _error = false;
  _escCount = 1;
  _initEsc = 0;
  _lastMask = 0;
  _found = NULL;
  for (unsigned i = 0; i < 256; i++)
  {
    _ns2BsIndx[i] = (Byte)(i < 6 ? 2 * i : i < 50 ? 12 : 14);
    _ns2Indx[i] = (Byte)(i < 4 ? i : i < 12 ? 4 + ((i - 4) >> 1) : i < 44 ? 8 + ((i - 12) >> 2) : 16 + ((i - 44) >> 3));
  }
  _dummySee.Summ = 0;
  _dummySee.Count = 0;
  _dummySee.Shift = 7;
  _rc.Init(in, true, 0x10000);
  return Restart() ? S_OK : S_FALSE;
}

UInt32 CBrimstone::AllocUnits(unsigned num)
{
  const unsigned index = _units2Index[num - 1];
  if (_freeList[index] != 0)
    return Take(index);
  if (Bytes(index) <= _highUnit - _lowUnit)
  {
    const UInt32 ref = _lowUnit;
    _lowUnit += Bytes(index);
    return ref;
  }
  for (unsigned i = index + 1; i < kNumIndexes; i++)
    if (_freeList[i] != 0)
    {
      const UInt32 ref = Take(i);
      Split(ref, i, index);
      return ref;
    }
  return 0;
}

UInt32 CBrimstone::Expand(UInt32 oldRef, unsigned oldNum)
{
  const unsigned oldIndex = _units2Index[oldNum - 1];
  if (oldIndex == _units2Index[oldNum])
    return oldRef;
  const UInt32 ref = AllocUnits(oldNum + 1);
  if (ref != 0)
  {
    memcpy(_mem + ref, _mem + oldRef, Bytes(oldIndex));
    Insert(oldRef, oldIndex);
  }
  return ref;
}

UInt32 CBrimstone::Shrink(UInt32 oldRef, unsigned oldNum, unsigned newNum)
{
  const unsigned oldIndex = _units2Index[oldNum - 1];
  const unsigned newIndex = _units2Index[newNum - 1];
  if (oldIndex == newIndex)
    return oldRef;
  if (_freeList[newIndex] != 0)
  {
    const UInt32 ref = Take(newIndex);
    memcpy(_mem + ref, _mem + oldRef, Bytes(newIndex));
    Insert(oldRef, oldIndex);
    return ref;
  }
  Split(oldRef, oldIndex, newIndex);
  return oldRef;
}

CPpmContext *CBrimstone::NewContext()
{
  CPpmContext *c = Ctx(AllocContext());
  if (c)
    memset(c, 0, sizeof(*c));
  return c;
}

CPpmContext *CBrimstone::NewChild(CPpmContext *suffix, CPpmState *suffixState, const CPpmState *first)
{
  CPpmContext *c = NewContext();
  if (c)
  {
    c->Suffix = Ref(suffix);
    suffixState->Successor = Ref(c);
    if (first)
      c->U.One = *first;
  }
  return c;
}

bool CBrimstone::Restart()
{
  memset(_freeList, 0, sizeof(_freeList));
  _lowUnit = kUnitSize;
  _highUnit = kUnitSize + _memSize / kUnitSize * kUnitSize;
  memset(_charMask, 0, sizeof(_charMask));
  _prevSuccess = 0;
  _orderFall = 1;

  _max = NewContext();
  if (!_max)
    return false;
  _max->Last = 255;
  _max->U.M.SummFreq = 385;
  _max->U.M.States = AllocUnits(256 / 2);
  if (_max->U.M.States == 0)
    return false;
  CPpmState *state = States(_max);
  for (unsigned i = 0; i < 256; i++)
  {
    state[i].Symbol = (Byte)i;
    state[i].Freq = (Byte)(i < 0x80 ? 2 : 1);
    state[i].Successor = 0;
  }
  for (unsigned i = 1; ; i++)
  {
    _max = NewChild(_max, state, NULL);
    if (!_max)
      return false;
    if (i == _maxOrder)
      break;
    state = &_max->U.One;
    state->Symbol = 0;
    state->Freq = 1;
  }
  _max->Flags = 1;
  _med = _min = Ctx(_max->Suffix);

  static const UInt16 k_InitBinEsc[16] =
  {
    0x3CDD, 0x1F3F, 0x59BF, 0x48F3, 0x5FFB, 0x5545, 0x63D1, 0x5D9D,
    0x64A1, 0x5ABC, 0x6632, 0x6051, 0x68F6, 0x549B, 0x6BCA, 0x3AB0
  };
  for (unsigned i = 0; i < 128; i++)
    for (unsigned k = 0; k < 16; k++)
      _binSumm[i][k] = (UInt16)((1 << 14) - k_InitBinEsc[k] / (i + 2));
  for (unsigned i = 0; i < 43; i++)
    for (unsigned k = 0; k < 8; k++)
    {
      CSee &s = _see[i][k];
      s.Shift = 7 - 4;
      s.Summ = (UInt16)((4 * i + 10) << s.Shift);
      s.Count = 3;
    }
  return true;
}

// the context's state of a symbol it has
CPpmState *CBrimstone::Find(CPpmContext *c, Byte symbol)
{
  const unsigned num = NumStates(c);
  if (num == 1)
    return &c->U.One;
  CPpmState *s = States(c);
  for (unsigned i = 0; i < num; i++)
    if (s[i].Symbol == symbol)
      return &s[i];
  _error = true;
  return NULL;
}

int CBrimstone::NextByte()
{
  if (_error)
    return -2;
  if (!_min)
    return -1;
  if (NumStates(_min) != 1)
    Decode1(_min);
  else
    DecodeBin(_min);
  while (!_found)
  {
    do
    {
      if (_error || _rc.Error)
        return -2;
      _orderFall++;
      _min = Ctx(_min->Suffix);
      if (!_min)
        return -1;
    }
    while (_min->Last == _lastMask);
    Decode2(_min);
  }
  if (_error || _rc.Error)
  {
    _error = true;
    return -2;
  }
  const Byte b = _found->Symbol;
  CPpmContext *next = Ctx(_found->Successor);
  if (_orderFall == 0 && next && next->Flags == 0)
    _min = _med = next;
  else
  {
    UpdateModel();
    if (_escCount == 0)
    {
      _escCount = 1;
      memset(_charMask, 0, sizeof(_charMask));
    }
  }
  return b;
}

void CBrimstone::UpdateModel()
{
  const CPpmState fs = *_found;
  CPpmState *state = NULL;
  if (fs.Freq < kMaxFreq / 4 && _min->Suffix != 0)
  {
    CPpmContext *c = Ctx(_min->Suffix);
    if (NumStates(c) != 1)
    {
      state = Find(c, fs.Symbol);
      if (!state)
        return;
      if (state != States(c) && state[0].Freq >= state[-1].Freq)
      {
        const CPpmState t = state[0];
        state[0] = state[-1];
        state[-1] = t;
        state--;
      }
      if (state->Freq < 7 * kMaxFreq / 8)
      {
        state->Freq = (Byte)(state->Freq + 2);
        c->U.M.SummFreq = (UInt16)(c->U.M.SummFreq + 2);
      }
    }
    else
    {
      state = &c->U.One;
      if (state->Freq < 32)
        state->Freq++;
    }
  }

  CPpmContext *successor = NULL;
  unsigned skipCount = 0;
  bool restart = false;
  if (_orderFall == 0)
  {
    if (MakeRoot(2, NULL))
    {
      _min = _med = Ctx(fs.Successor);
      return;
    }
    restart = true;
  }
  else if (--_orderFall == 0)
  {
    successor = Ctx(fs.Successor);
    skipCount = 1;
  }
  else
  {
    successor = NewContext();
    if (successor)
      successor->Flags = 1;
    else
      restart = true;
  }
  if (_error)
    return;

  if (!restart)
  {
    if (_max->Flags == 1)
    {
      _max->U.One.Symbol = fs.Symbol;
      _max->U.One.Successor = Ref(successor);
    }
    const unsigned minNum = NumStates(_min);
    const int s0 = (int)_min->U.M.SummFreq - (int)minNum - ((int)fs.Freq - 1);
    for (CPpmContext *c = _med; c != _min; c = Ctx(c->Suffix))
    {
      if (!c)
      {
        _error = true;
        return;
      }
      const unsigned num = NumStates(c);
      if (num == 0 || num > 255)
      {
        _error = true;
        return;
      }
      if (num != 1)
      {
        if ((num & 1) == 0)
        {
          const UInt32 ref = Expand(c->U.M.States, num >> 1);
          if (ref == 0)
          {
            restart = true;
            break;
          }
          c->U.M.States = ref;
        }
        if (4 * num <= minNum && c->U.M.SummFreq <= 8 * num)
          c->U.M.SummFreq = (UInt16)(c->U.M.SummFreq + 2);
        if (2 * num < minNum)
          c->U.M.SummFreq++;
      }
      else
      {
        const UInt32 ref = AllocUnits(1);
        if (ref == 0)
        {
          restart = true;
          break;
        }
        CPpmState *s = Ptr<CPpmState>(ref);
        s[0] = c->U.One;
        c->U.M.States = ref;
        if (s[0].Freq < kMaxFreq / 4 - 1)
          s[0].Freq = (Byte)(s[0].Freq * 2);
        else
          s[0].Freq = kMaxFreq - 4;
        c->U.M.SummFreq = (UInt16)(s[0].Freq + _initEsc + (minNum > 3 ? 1 : 0));
      }
      const UInt32 cf = 2 * (UInt32)fs.Freq * ((UInt32)c->U.M.SummFreq + 6);
      const UInt32 sf = (UInt32)(s0 + (int)c->U.M.SummFreq);
      unsigned freq;
      if (cf < 6 * sf)
      {
        freq = cf >= 4 * sf ? 3 : cf > sf ? 2 : 1;
        c->U.M.SummFreq = (UInt16)(c->U.M.SummFreq + 3);
      }
      else
      {
        freq = cf >= 15 * sf ? 7 : cf >= 12 * sf ? 6 : cf >= 9 * sf ? 5 : 4;
        c->U.M.SummFreq = (UInt16)(c->U.M.SummFreq + freq);
      }
      CPpmState &added = States(c)[num];
      added.Successor = Ref(successor);
      added.Symbol = fs.Symbol;
      added.Freq = (Byte)freq;
      c->Last = (Byte)num;
    }
  }

  if (!restart)
  {
    if (fs.Successor != 0)
    {
      if (Ctx(fs.Successor)->Flags == 1)
        restart = !MakeRoot(skipCount, state);
      if (!restart)
        _min = Ctx(_found->Successor);
    }
    else
    {
      _found->Successor = Ref(successor);
      _orderFall++;
    }
  }
  if (_error)
    return;
  if (restart)
  {
    if (!Restart())
      _error = true;
    _escCount = 0;
    return;
  }
  _med = _min;
  if (!successor)
    _error = true;
  _max = successor;
}

bool CBrimstone::MakeRoot(unsigned skipCount, CPpmState *state)
{
  CPpmContext *c = _min;
  CPpmContext *up = Ctx(_found->Successor);
  CPpmState *list[kMaxOrder + 2];
  unsigned n = 0;
  if (!up)
  {
    _error = true;
    return true;
  }
  bool skip = false;
  if (skipCount == 0)
  {
    list[n++] = _found;
    if (c->Suffix == 0)
      skip = true;
  }
  else if (skipCount == 2)
    c = Ctx(c->Suffix);

  if (!skip && state)
  {
    c = c ? Ctx(c->Suffix) : NULL;
    if (Ctx(state->Successor) != up)
    {
      c = Ctx(state->Successor);
      skip = true;
    }
    else
    {
      list[n++] = state;
      if (!c || c->Suffix == 0)
        skip = true;
    }
  }
  if (!skip)
    do
    {
      c = c ? Ctx(c->Suffix) : NULL;
      state = c ? Find(c, _found->Symbol) : NULL;
      if (!state || n > kMaxOrder)
      {
        _error = true;
        return true;
      }
      if (Ctx(state->Successor) != up)
      {
        c = Ctx(state->Successor);
        break;
      }
      list[n++] = state;
    }
    while (c->Suffix != 0);
  if (!c)
  {
    _error = true;
    return true;
  }

  CPpmState *upState = &up->U.One;
  if (NumStates(c) != 1)
  {
    state = Find(c, upState->Symbol);
    if (!state)
      return true;
    const int cf = (int)state->Freq - 1;
    const int s0 = (int)c->U.M.SummFreq - c->Last - 1 - cf;
    if (2 * cf <= s0)
      upState->Freq = (Byte)(5 * cf > s0 ? 2 : 1);
    else if (s0 <= 0)
    {
      _error = true;
      return true;
    }
    else
      upState->Freq = (Byte)(1 + (2 * cf + 3 * s0 - 1) / (2 * s0));
  }
  else
    upState->Freq = c->U.One.Freq;

  while (n != 0)
  {
    c = NewChild(c, list[--n], upState);
    if (!c)
      return false;
  }
  if (_orderFall == 0)
  {
    up->Last = 0;
    up->Flags = 0;
    up->Suffix = Ref(c);
  }
  return true;
}

void CBrimstone::DecodeBin(CPpmContext *c)
{
  static const Byte k_ExpEscape[16] = { 25, 14, 9, 7, 5, 5, 4, 4, 4, 3, 3, 3, 2, 2, 2, 2 };
  CPpmState *rs = &c->U.One;
  const CPpmContext *suffix = Ctx(c->Suffix);
  if (!suffix || rs->Freq == 0 || rs->Freq > 128)
  {
    _error = true;
    _found = rs;
    return;
  }
  UInt16 &bs = _binSumm[rs->Freq - 1][_prevSuccess + _ns2BsIndx[suffix->Last]];
  const unsigned bit = _rc.WeightedBit(bs, 1 << 14);
  const unsigned mean = ((unsigned)bs + (1 << 5)) >> 7;
  if (bit == 0)
  {
    _prevSuccess = 1;
    _found = rs;
    if (rs->Freq < 128)
      rs->Freq++;
    bs = (UInt16)(bs + (1 << 7) - mean);
  }
  else
  {
    _prevSuccess = 0;
    _found = NULL;
    _lastMask = 0;
    _charMask[rs->Symbol] = _escCount;
    bs = (UInt16)(bs - mean);
    _initEsc = k_ExpEscape[(bs >> 10) & 15];
  }
}

void CBrimstone::Decode1(CPpmContext *c)
{
  const UInt32 scale = c->U.M.SummFreq;
  const UInt32 count = _rc.Count(scale);
  CPpmState *s = States(c);
  if (!s || c->Flags != 0)
  {
    _error = true;
    _found = &c->U.One;
    return;
  }
  UInt32 high = s[0].Freq;
  if (count < high)
  {
    _rc.Remove(0, high);
    _prevSuccess = (Byte)(2 * high > scale ? 1 : 0);
    _found = s;
    s[0].Freq = (Byte)(high + 4);
    c->U.M.SummFreq = (UInt16)(scale + 4);
    if (high + 4 > kMaxFreq)
      Rescale(c);
    return;
  }
  _prevSuccess = 0;
  for (unsigned i = 1; i <= c->Last; i++)
  {
    high += s[i].Freq;
    if (high > count)
    {
      _rc.Remove(high - s[i].Freq, high);
      s[i].Freq = (Byte)(s[i].Freq + 4);
      c->U.M.SummFreq = (UInt16)(scale + 4);
      _found = &s[i];
      if (s[i].Freq > s[i - 1].Freq)
      {
        const CPpmState t = s[i];
        s[i] = s[i - 1];
        s[i - 1] = t;
        _found = &s[i - 1];
        if (_found->Freq > kMaxFreq)
          Rescale(c);
      }
      return;
    }
  }
  if (high >= scale)
  {
    _error = true;
    _found = s;
    return;
  }
  _rc.Remove(high, scale);
  _lastMask = c->Last;
  _found = NULL;
  for (unsigned i = 0; i <= c->Last; i++)
    _charMask[s[i].Symbol] = _escCount;
}

void CBrimstone::Decode2(CPpmContext *c)
{
  const int n = (int)c->Last - _lastMask;
  CPpmState *s = States(c);
  if (n <= 0 || !s || c->Flags != 0)
  {
    _error = true;
    _found = &c->U.One;
    return;
  }
  CSee *see = &_dummySee;
  _scale = 1;
  if (c->Last != 255)
  {
    const CPpmContext *suffix = Ctx(c->Suffix);
    see = &_see[_ns2Indx[n - 1]][
        (suffix && n < (int)suffix->Last - c->Last ? 1 : 0)
        + (c->U.M.SummFreq < 11 * NumStates(c) ? 2 : 0)
        + (_lastMask + 1 > n ? 4 : 0)];
    _scale = see->Mean();
  }
  CPpmState *ps[256];
  UInt32 total = 0;
  unsigned k = 0;
  for (int i = 0; i < n; i++)
  {
    while (k <= c->Last && _charMask[s[k].Symbol] == _escCount)
      k++;
    if (k > c->Last)
    {
      _error = true;
      _found = s;
      return;
    }
    total += s[k].Freq;
    ps[i] = &s[k++];
  }
  _scale += total;
  const UInt32 count = _rc.Count(_scale);
  if (count < total)
  {
    int i = 0;
    UInt32 high = ps[0]->Freq;
    while (high <= count && i + 1 < n)
      high += ps[++i]->Freq;
    _rc.Remove(high - ps[i]->Freq, high);
    see->Update();
    _found = ps[i];
    _found->Freq = (Byte)(_found->Freq + 4);
    c->U.M.SummFreq = (UInt16)(c->U.M.SummFreq + 4);
    if (_found->Freq > kMaxFreq)
      Rescale(c);
    _escCount++;
  }
  else
  {
    _rc.Remove(total, _scale);
    _lastMask = c->Last;
    see->Summ = (UInt16)(see->Summ + _scale);
    for (int i = 0; i < n; i++)
      _charMask[ps[i]->Symbol] = _escCount;
  }
}

void CBrimstone::Rescale(CPpmContext *c)
{
  CPpmState *s = States(c);
  const unsigned n = (unsigned)c->Last + 1;
  _found->Freq = (Byte)(_found->Freq + 4);
  int esc = (int)c->U.M.SummFreq + 4;
  const unsigned adder = _orderFall == 0 ? 0 : 1;
  unsigned sum = 0;
  for (unsigned i = 0; i < n; i++)
  {
    esc -= s[i].Freq;
    s[i].Freq = (Byte)((s[i].Freq + adder) >> 1);
    sum += s[i].Freq;
    if (i > 0 && s[i].Freq > s[i - 1].Freq)
    {
      const CPpmState t = s[i];
      unsigned j = i - 1;
      while (j > 0 && t.Freq > s[j - 1].Freq)
        j--;
      memmove(&s[j + 1], &s[j], sizeof(CPpmState) * (i - j));
      s[j] = t;
    }
  }
  if (s[n - 1].Freq == 0)
  {
    unsigned zeros = 1;
    while (zeros < n && s[n - 1 - zeros].Freq == 0)
      zeros++;
    if (zeros == n)
    {
      _error = true;
      return;
    }
    esc += (int)zeros;
    c->Last = (Byte)(c->Last - zeros);
    if (c->Last == 0)
    {
      CPpmState t = s[0];
      do
      {
        t.Freq = (Byte)((t.Freq + 1) >> 1);
        esc >>= 1;
      }
      while (esc > 1);
      Insert(c->U.M.States, _units2Index[((n + 1) >> 1) - 1]);
      c->U.One = t;
      _found = &c->U.One;
      return;
    }
    const unsigned n0 = (n + 1) >> 1;
    const unsigned n1 = ((unsigned)c->Last + 2) >> 1;
    if (n0 != n1)
      c->U.M.States = Shrink(c->U.M.States, n0, n1);
  }
  c->U.M.SummFreq = (UInt16)(sum + ((esc + 1) >> 1));
  // the one over the limit is the most frequent
  _found = States(c);
}

}

static HRESULT Brimstone(CIn &in, COut &out)
{
  const unsigned memBits = in.ReadByte();
  const unsigned order = in.ReadByte();
  CBrimstone *dec = new CBrimstone;
  HRESULT res = dec->Init(in, memBits, order);
  while (res == S_OK && !out.Full())
  {
    const int b = dec->NextByte();
    if (b < 0)
    {
      if (b != -1)
        res = S_FALSE;
      break;
    }
    out.Put((Byte)b);
  }
  delete dec;
  return res;
}

// ---------- block sorting ----------

static bool UnsortBwt(Byte *dest, const Byte *src, size_t size, size_t index, UInt32 *transform)
{
  if (index >= size)
    return false;
  size_t counts[256];
  memset(counts, 0, sizeof(counts));
  for (size_t i = 0; i < size; i++)
    counts[src[i]]++;
  size_t total = 0;
  for (unsigned i = 0; i < 256; i++)
  {
    const size_t c = counts[i];
    counts[i] = total;
    total += c;
  }
  for (size_t i = 0; i < size; i++)
    transform[counts[src[i]]++] = (UInt32)i;
  for (size_t i = 0; i < size; i++)
  {
    index = transform[index];
    dest[i] = src[index];
  }
  return true;
}

// sorted by the 4 bytes after each only (Schindler's transform)
static bool UnsortSt4(Byte *dest, const Byte *src, size_t size, size_t first, UInt32 *transform)
{
  const UInt32 kIndirect = 0x800000;
  if (first >= size || size > kIndirect)
    return false;
  UInt32 counts[256], starts[256];
  memset(counts, 0, sizeof(counts));
  CObjArray<UInt32> pairs(0x10000);
  memset(pairs, 0, 0x10000 * sizeof(UInt32));
  for (size_t i = 0; i < size; i++)
    counts[src[i]]++;
  UInt32 total = 0;
  for (unsigned i = 0; i < 256; i++)
  {
    const UInt32 count = counts[i];
    starts[i] = counts[i] = total;
    for (UInt32 j = 0; j < count; j++)
      pairs[((UInt32)src[total + j] << 8) | i]++;
    total += count;
  }

  // where a new 4-byte context starts
  Byte *bits = dest;
  memset(bits, 0, (size + 7) / 8);
  UInt32 seen[256];
  memset(seen, 0xFF, sizeof(seen));
  total = 0;
  for (unsigned i = 0; i < 0x10000; i++)
  {
    const UInt32 count = pairs[i];
    for (UInt32 j = 0; j < count; j++)
    {
      const Byte b = src[total + j];
      const UInt32 x = counts[b]++;
      if (seen[b] != total)
      {
        seen[b] = total;
        bits[x >> 3] = (Byte)(bits[x >> 3] | (1 << (x & 7)));
      }
    }
    total += count;
  }

  memset(seen, 0, sizeof(seen));
  UInt32 start = 0;
  for (UInt32 i = 0; i < (UInt32)size; i++)
  {
    if (((bits[i >> 3] >> (i & 7)) & 1) != 0)
      start = i;
    const Byte b = src[i];
    UInt32 t;
    if (start < seen[b])
      t = (seen[b] - 1) | kIndirect;
    else
    {
      t = starts[b];
      seen[b] = i + 1;
    }
    starts[b]++;
    transform[i] = t | ((UInt32)b << 24);
  }

  size_t index = first;
  UInt32 t = transform[first];
  for (size_t i = 0; i < size; i++)
  {
    if ((t & kIndirect) != 0)
    {
      const size_t k = t & (kIndirect - 1);
      if (k >= size)
        return false;
      index = transform[k] & (kIndirect - 1);
      transform[k]++;
    }
    else
    {
      transform[index]++;
      index = t & (kIndirect - 1);
    }
    if (index >= size)
      return false;
    t = transform[index];
    dest[i] = (Byte)(t >> 24);
  }
  return true;
}

// ---------- Cyanide ----------

namespace {

struct CFreqModel
{
  unsigned Num;
  UInt32 Freqs[256];
  UInt32 Map[256];

  void Init(unsigned num)
  {
    Num = num;
    for (unsigned i = 0; i < num; i++)
    {
      Freqs[i] = 1;
      Map[i] = num - 1 - i;
    }
  }
  unsigned Bump(unsigned index, UInt32 limit)
  {
    UInt32 total = 0;
    for (unsigned i = 0; i < Num; i++)
      total += Freqs[i];
    if (total >= limit)
      for (unsigned i = 0; i < Num; i++)
        Freqs[i] = (Freqs[i] + 1) / 2;
    unsigned last = index;
    while (last < Num - 1 && Freqs[last + 1] == Freqs[index])
      last++;
    if (last != index)
    {
      const UInt32 t = Map[index];
      Map[index] = Map[last];
      Map[last] = t;
    }
    Freqs[last]++;
    return last;
  }
};

}

static bool CyanideSymbols(CIn &in, Byte *dest, size_t size, unsigned numSymbols)
{
  static const Byte k_Groups[27] = { 0,1,2,3,4,5,6,7,8,3,9,10,3,4,5,11,11,8,6,2,5,6,7,8,12,12,13 };
  CRange rc;
  rc.Init(in, true, 0x10000);
  UInt32 markov[14][3];
  memset(markov, 0, sizeof(markov));

  CObjArray<CFreqModel> low(8);
  CFreqModel high;
  unsigned shift = 1;
  for (unsigned rem = numSymbols; rem != 0; shift++)
  {
    unsigned n = 1u << shift;
    if (rem < (3u << shift))
      n = rem;
    low[shift - 1].Init(n);
    rem -= n;
  }
  high.Init(shift);

  unsigned prev = 0, prev2 = 0, prev3 = 0;
  bool zeros = true;
  for (size_t i = 0; i < size; i++)
  {
    if (rc.Error)
      return false;
    const unsigned group = k_Groups[prev3 * 9 + prev2 * 3 + prev];
    UInt32 *m = markov[group];
    // the three in rising order (XADMaster's, equal ones included)
    unsigned map[3];
    if (m[0] < m[1])
    {
      if (m[0] >= m[2])     { map[0] = 2; map[1] = 0; map[2] = 1; }
      else if (m[1] < m[2]) { map[0] = 0; map[1] = 1; map[2] = 2; }
      else                  { map[0] = 0; map[1] = 2; map[2] = 1; }
    }
    else
    {
      if (m[1] >= m[2])     { map[0] = 2; map[1] = 1; map[2] = 0; }
      else if (m[2] < m[0]) { map[0] = 1; map[1] = 2; map[2] = 0; }
      else                  { map[0] = 1; map[1] = 0; map[2] = 2; }
    }
    UInt32 freqs[3];
    for (unsigned k = 0; k < 3; k++)
      freqs[k] = m[map[k]] + 1;
    const unsigned sym = map[rc.Symbol(freqs, 3)];

    if (sym == 0 && !zeros && group == 0)
    {
      zeros = true;
      m[0] = (m[0] >> 1) + 3;
      m[1] >>= 1;
      m[2] >>= 1;
      dest[i] = 0;
    }
    else
    {
      if (sym != 0)
        zeros = false;
      if (freqs[0] + freqs[1] + freqs[2] > (zeros ? 4096u : 128u))
        for (unsigned k = 0; k < 3; k++)
          m[k] >>= 1;
      m[sym] += 2;
      if (sym < 2)
        dest[i] = (Byte)sym;
      else
      {
        const unsigned h = rc.Symbol(high.Freqs, high.Num);
        const unsigned bits = high.Map[h];
        high.Bump(high.Bump(h, 0x100), 0x10000);
        if (bits == 0)
          dest[i] = 2;
        else
        {
          CFreqModel &lm = low[bits - 1];
          const unsigned l = rc.Symbol(lm.Freqs, lm.Num);
          dest[i] = (Byte)((1u << bits) + lm.Map[l] + 1);
          const UInt32 limit = lm.Num * 128;
          lm.Bump(l, limit > 0x4000 ? 0x4000 : limit);
        }
      }
    }
    prev3 = prev2;
    prev2 = prev;
    prev = sym;
  }
  return !rc.Error;
}

// move to front, where a byte goes first only if it was second
static void UnMtfCyanide(Byte *data, size_t size)
{
  Byte table[256];
  for (unsigned i = 0; i < 256; i++)
    table[i] = (Byte)i;
  unsigned last = 1;
  for (size_t i = 0; i < size; i++)
  {
    const unsigned sym = data[i];
    const Byte b = data[i] = table[sym];
    if (sym == 0)
      last = 0;
    else if (sym == 1)
    {
      if (last >= 2)
      {
        table[1] = table[0];
        table[0] = b;
      }
    }
    else
    {
      memmove(table + 2, table + 1, sym - 1);
      table[1] = b;
    }
    if (last < 2)
      last++;
  }
}

static HRESULT Cyanide(CIn &in, COut &out)
{
  in.ReadByte();
  CByteBuffer sorted;
  CObjArray<UInt32> transform;
  size_t alloced = 0;
  while (!out.Full())
  {
    const unsigned marker = in.ReadByte();
    if (marker == 0xFF)
      break;
    if (marker != 0x77)
      return S_FALSE;
    const UInt32 size = in.ReadBe32();
    const UInt32 first = in.ReadBe32();
    const unsigned numSymbols = in.ReadByte();
    if (size > out.Rem())
      return S_FALSE;
    if (size == 0)
      continue;
    if (alloced < size)
    {
      alloced = 0;
      sorted.Alloc(size);
      transform.Alloc(size);
      alloced = size;
    }
    if (!CyanideSymbols(in, sorted, size, numSymbols))
      return S_FALSE;
    UnMtfCyanide(sorted, size);
    if (!UnsortBwt(out.Data + out.Pos, sorted, size, first, transform))
      return S_FALSE;
    out.Pos += size;
  }
  return S_OK;
}

// ---------- Darkhorse ----------

namespace {

class CDarkhorse
{
  CRange _rc;
  UInt32 _flags[4], _flag2;
  UInt32 _lits[16][256], _lits2[16][256][2];
  UInt32 _rec1, _rec2, _rec3, _recs[4];
  UInt32 _len, _short[4][16], _long[256];
  UInt32 _distLens[4][64], _dists[10][32], _distLow[16];
  UInt32 _recent[4];

  unsigned Bit(UInt32 &weight)
  {
    const unsigned bit = _rc.WeightedBit2(weight, 12);
    if (bit == 0)
      weight += (0x1000 - weight) >> 5;
    else
      weight -= weight >> 5;
    return bit;
  }
  unsigned Bits(UInt32 *weights, unsigned num)
  {
    unsigned v = 1;
    for (unsigned i = 0; i < num; i++)
      v = (v << 1) | Bit(weights[v]);
    return v - (1u << num);
  }
  Byte Literal(unsigned prev, int guess);
  unsigned Length(unsigned index)
  {
    if (Bit(_len) == 0)
      return Bits(_short[index], 4);
    return Bits(_long, 8) + 16;
  }
  UInt32 Distance(unsigned len);
  void SetRecent(unsigned from, UInt32 distance)
  {
    for (; from != 0; from--)
      _recent[from] = _recent[from - 1];
    _recent[0] = distance;
  }
public:
  HRESULT Decode(CIn &in, COut &out);
};

Byte CDarkhorse::Literal(unsigned prev, int guess)
{
  unsigned v = 1;
  prev >>= 4;
  if (guess >= 0)
    while (v < 0x100)
    {
      const unsigned g = ((unsigned)guess >> 7) & 1;
      const unsigned bit = Bit(_lits2[prev][v][g]);
      v = (v << 1) | bit;
      if (bit != g)
        break;
      guess <<= 1;
    }
  while (v < 0x100)
    v = (v << 1) | Bit(_lits[prev][v]);
  return (Byte)v;
}

UInt32 CDarkhorse::Distance(unsigned len)
{
  const unsigned sym = Bits(_distLens[len - 2 > 3 ? 3 : len - 2], 6);
  if (sym < 4)
    return sym;
  if (sym >= 60)
    return Bits(_distLow, 4);   // (not in valid streams; as XADMaster reads it)
  const unsigned numBits = (sym >> 1) - 1;
  UInt32 v = (UInt32)(2 | (sym & 1)) << numBits;
  if (sym < 14)
    return v + Bits(_dists[sym - 4], numBits);
  for (unsigned i = numBits; i > 4;)
    v += (UInt32)_rc.Bit() << --i;
  return v + Bits(_distLow, 4);
}

HRESULT CDarkhorse::Decode(CIn &in, COut &out)
{
  const size_t start = out.Pos;
  #define INIT_WEIGHTS(a) for (size_t i = 0; i < sizeof(a) / sizeof(UInt32); i++) ((UInt32 *)(void *)&a)[i] = 0x800;
  INIT_WEIGHTS(_flags)
  INIT_WEIGHTS(_flag2)
  INIT_WEIGHTS(_lits)
  INIT_WEIGHTS(_lits2)
  INIT_WEIGHTS(_rec1)
  INIT_WEIGHTS(_rec2)
  INIT_WEIGHTS(_rec3)
  INIT_WEIGHTS(_recs)
  INIT_WEIGHTS(_len)
  INIT_WEIGHTS(_short)
  INIT_WEIGHTS(_long)
  INIT_WEIGHTS(_distLens)
  INIT_WEIGHTS(_dists)
  INIT_WEIGHTS(_distLow)
  #undef INIT_WEIGHTS
  memset(_recent, 0, sizeof(_recent));
  in.ReadByte();
  _rc.Init(in, false, 0);
  int next = -1;    // what followed the last match where it came from
  while (!out.Full())
  {
    const size_t pos = out.Pos - start;
    const unsigned index = (unsigned)pos & 3;
    if (Bit(_flags[index]) == 0)
    {
      out.Put(Literal(pos != 0 ? out.Data[out.Pos - 1] : 0, next));
      next = -1;
    }
    else
    {
      unsigned len;
      UInt32 dist;
      if (Bit(_flag2) == 0)
      {
        len = Length(index) + 2;
        if (len == 0x111)
          break;    // the end
        dist = Distance(len);
        SetRecent(3, dist);
      }
      else
      {
        unsigned r;
        bool one = false;
        if (Bit(_rec1) == 0)
        {
          r = 0;
          one = Bit(_recs[index]) == 0;
        }
        else if (Bit(_rec2) == 0)
          r = 1;
        else
          r = 2 + Bit(_rec3);
        dist = _recent[r];
        if (one)
          len = 1;
        else
        {
          SetRecent(r, dist);
          len = Length(index) + 2;
        }
      }
      // (a distance is one less than the offset)
      const UInt64 back = (UInt64)dist + 1;
      const UInt64 k = len % back;
      next = back - k <= pos ? out.Data[out.Pos - (size_t)(back - k)] : 0;
      if (back <= pos)
        out.Match((UInt32)back, len);
      else
        for (; len != 0 && !out.Full(); len--)
        {
          const size_t p = out.Pos - start;
          out.Put(back <= p ? out.Data[out.Pos - (size_t)back] : 0);
        }
    }
    if (_rc.Error)
      return S_FALSE;
  }
  return _rc.Error ? S_FALSE : S_OK;
}

}

static HRESULT Darkhorse(CIn &in, COut &out)
{
  in.ReadByte();    // the window's size, in bits
  CDarkhorse *dec = new CDarkhorse;
  const HRESULT res = dec->Decode(in, out);
  delete dec;
  return res;
}

// ---------- Deflate, with up to 64 distance codes ----------

static HRESULT Deflate(CIn &in, COut &out)
{
  if (in.ReadByte() != 15)    // the window's size, in bits
    return E_NOTIMPL;
  for (;;)
  {
    const bool last = in.BitsLe(1) != 0;
    const unsigned type = in.BitsLe(2);
    if (type == 0)
    {
      in.Align();
      unsigned n = in.BitsLe(16);
      if ((in.BitsLe(16) ^ 0xFFFF) != n)
        return S_FALSE;
      for (; n != 0 && !out.Full(); n--)
      {
        if (in.AtEnd())
          return S_FALSE;
        out.Put(in.ReadByte());
      }
    }
    else if (type == 3)
      return S_FALSE;
    else
    {
      Byte lens[288 + 64];
      unsigned numLits = 288, numDists = 32;
      if (type == 1)
      {
        memset(lens, 8, 144);
        memset(lens + 144, 9, 112);
        memset(lens + 256, 7, 24);
        memset(lens + 280, 8, 8);
        memset(lens + 288, 5, 32);
      }
      else
      {
        numLits = in.BitsLe(5) + 257;
        numDists = in.BitsLe(6) + 1;
        const unsigned numMeta = in.BitsLe(4) + 4;
        static const Byte k_Order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
        Byte metaLens[19];
        memset(metaLens, 0, sizeof(metaLens));
        for (unsigned i = 0; i < numMeta; i++)
          metaLens[k_Order[i]] = (Byte)in.BitsLe(3);
        CPrefixCode meta;
        if (!meta.Build(metaLens, 19))
          return S_FALSE;
        for (unsigned i = 0; i < numLits + numDists;)
        {
          const int sym = meta.DecodeLe(in);
          if (sym < 0 || in.Bad())
            return S_FALSE;
          if (sym < 16)
          {
            lens[i++] = (Byte)sym;
            continue;
          }
          unsigned n;
          Byte v = 0;
          if (sym == 16)
          {
            if (i == 0)
              return S_FALSE;
            v = lens[i - 1];
            n = in.BitsLe(2) + 3;
          }
          else if (sym == 17)
            n = in.BitsLe(3) + 3;
          else
            n = in.BitsLe(7) + 11;
          if (n > numLits + numDists - i)
            return S_FALSE;
          memset(lens + i, v, n);
          i += n;
        }
      }
      CPrefixCode lits, dists;
      if (!lits.Build(lens, numLits) || !dists.Build(lens + numLits, numDists))
        return S_FALSE;
      while (!out.Full())
      {
        const int sym = lits.DecodeLe(in);
        if (sym < 0 || in.Bad())
          return S_FALSE;
        if (sym < 256)
        {
          out.Put((Byte)sym);
          continue;
        }
        if (sym == 256)
          break;
        unsigned len = 258;
        if (sym < 265)
          len = (unsigned)sym - 254;
        else if (sym < 285)
        {
          const unsigned n = ((unsigned)sym - 261) >> 2;
          len = ((4 + (((unsigned)sym - 261) & 3)) << n) + 3 + in.BitsLe(n);
        }
        const int d = dists.DecodeLe(in);
        if (d < 0 || d >= 32)
          return S_FALSE;
        UInt32 offset = (UInt32)d + 1;
        if (d >= 4)
        {
          const unsigned n = ((unsigned)d >> 1) - 1;
          offset = ((UInt32)(2 | (d & 1)) << n) + 1 + in.BitsLe(n);
        }
        out.Match(offset, len);
      }
    }
    if (last || out.Full())
      return S_OK;
    if (in.Bad())
      return S_FALSE;
  }
}

// ---------- stored, under RC4 ----------

static void Rc4Copy(CIn &in, COut &out)
{
  in.ReadByte();
  in.ReadByte();
  const Byte key = in.ReadByte();
  Byte s[256];
  for (unsigned i = 0; i < 256; i++)
    s[i] = (Byte)i;
  for (unsigned i = 0, j = 0; i < 256; i++)
  {
    j = (j + s[i] + key) & 255;
    const Byte t = s[i]; s[i] = s[j]; s[j] = t;
  }
  Byte i = 0, j = 0;
  while (!out.Full() && !in.AtEnd())
  {
    i++;
    const Byte a = s[i];
    j = (Byte)(j + a);
    const Byte b = s[j];
    s[i] = b;
    s[j] = a;
    out.Put((Byte)(in.ReadByte() ^ s[(Byte)(a + b)]));
  }
}

// ---------- Iron ----------

namespace {

class CIron
{
  UInt32 _limits[3];
  unsigned _byteShifts[3], _countShifts[3];
  bool _st4, _fancyMtf;

  // the adaptive weights, new for each block
  struct CModel
  {
    UInt32 Main[4], ByLastByte[256][4], ByHistory[4][256][4];
    UInt32 ByteLen[8], ByteLen2[8][8], ByteBits[8][128];
    UInt32 CountLen[4][16][24], CountLen2[256][24], CountBits[24][24];
    // move to front where the last bytes count for more than older ones
    Byte Mtf[256];
    UInt32 Order[257], Place[257], Score[257];
  };
  CModel _m;

  static unsigned Bit(CRange &rc, UInt32 &w, unsigned shift)
  {
    const unsigned bit = rc.WeightedBit(w, 0x1000);
    Adapt(w, bit, shift);
    return bit;
  }
  static unsigned Bit2(CRange &rc, UInt32 &w1, unsigned shift1, UInt32 &w2, unsigned shift2)
  {
    const unsigned bit = rc.WeightedBit((w1 + w2) / 2, 0x1000);
    Adapt(w1, bit, shift1);
    Adapt(w2, bit, shift2);
    return bit;
  }
  static void Adapt(UInt32 &w, unsigned bit, unsigned shift)
  {
    if (bit == 0)
      w += (0x1000 - w) >> shift;
    else
      w -= w >> shift;
  }
  Byte FancyMtf(Byte *history, size_t pos, unsigned index);
  bool Block(CIn &in, Byte *sorted, Byte *history, size_t size);
public:
  HRESULT Decode(CIn &in, COut &out);
};

Byte CIron::FancyMtf(Byte *history, size_t pos, unsigned index)
{
  UInt32 *order = _m.Order, *place = _m.Place, *score = _m.Score;
  const Byte b = (Byte)order[index];
  history[pos] = b;
  score[b] += 0x4000;
  for (UInt32 i = place[b]; i > 0; i--)
  {
    order[i] = order[i - 1];
    place[order[i]] = i;
  }
  order[0] = b;
  place[b] = 0;
  for (unsigned j = 0; j < 12; j++)
  {
    const size_t n = (size_t)1 << j;
    if (n > pos)
      break;
    const Byte old = history[pos - n];
    score[old] -= j == 0 ? 0x3801 : (UInt32)0x800 >> j;
    if (old != b)
    {
      UInt32 k = place[old];
      while (k < 255 && score[order[k + 1]] > score[old])
      {
        order[k] = order[k + 1];
        place[order[k]] = k;
        k++;
      }
      order[k] = old;
      place[old] = k;
    }
  }
  return b;
}

bool CIron::Block(CIn &in, Byte *sorted, Byte *history, size_t size)
{
  memset(&_m, 0, sizeof(_m));
  for (unsigned i = 0; i < 4; i++)
    _m.Main[i] = 1;
  #define INIT_WEIGHTS(a) for (size_t i = 0; i < sizeof(a) / sizeof(UInt32); i++) ((UInt32 *)(void *)&a)[i] = 0x800;
  INIT_WEIGHTS(_m.ByteLen)
  INIT_WEIGHTS(_m.ByteLen2)
  INIT_WEIGHTS(_m.ByteBits)
  INIT_WEIGHTS(_m.CountLen)
  INIT_WEIGHTS(_m.CountLen2)
  INIT_WEIGHTS(_m.CountBits)
  #undef INIT_WEIGHTS
  for (unsigned i = 0; i < 256; i++)
  {
    _m.Mtf[i] = (Byte)i;
    _m.Order[i] = _m.Place[i] = i;
  }

  CRange rc;
  in.ReadByte();
  rc.Init(in, false, 0);
  unsigned values = 0, lengths = 0, lastBits = 0;
  Byte lastByte = 0;
  size_t numRuns = 0;
  for (size_t i = 0; i < size;)
  {
    // which byte: its place in the list
    UInt32 *tables[3] = { _m.Main, _m.ByLastByte[lastByte], _m.ByHistory[lengths & 3][values] };
    UInt32 freqs[4];
    for (unsigned j = 0; j < 4; j++)
      freqs[j] = tables[0][j] + tables[1][j] + tables[2][j];
    const unsigned sym = rc.Symbol(freqs, 4);
    for (unsigned t = 0; t < 3; t++)
    {
      UInt32 *f = tables[t];
      f[sym] += 2;
      if (f[0] + f[1] + f[2] + f[3] > _limits[t])
        for (unsigned j = 0; j < 4; j++)
          f[j] = (f[j] + (t == 0 ? 1 : 0)) / 2;
    }
    unsigned value = sym;
    if (sym == 3)
    {
      unsigned bits = 0;
      while (bits < 6 && Bit2(rc, _m.ByteLen[bits], _byteShifts[0],
          _m.ByteLen2[lastBits][bits], _byteShifts[1]) != 0)
        bits++;
      value = 1;
      for (unsigned j = 0; j <= bits; j++)
        value = (value << 1) | Bit(rc, _m.ByteBits[bits][value], _byteShifts[2]);
      value++;
      lastBits = bits;
    }
    const unsigned index = (value + 1) & 0xFF;
    Byte b;
    if (_fancyMtf)
      b = FancyMtf(history, numRuns++, index);
    else
    {
      b = _m.Mtf[index];
      memmove(_m.Mtf + 1, _m.Mtf, index);
      _m.Mtf[0] = b;
    }

    // how many of it
    const unsigned shortValue = value < 3 ? value : 3;
    unsigned bits = 0;
    while (Bit2(rc, _m.CountLen[shortValue][lengths][bits], _countShifts[0],
        _m.CountLen2[b][bits], _countShifts[1]) != 0)
      if (++bits >= 24)
        return false;
    size_t count = 1;
    for (unsigned j = 0; j < bits; j++)
      count = (count << 1) | Bit(rc, _m.CountBits[bits][j], _countShifts[2]);
    if (rc.Error || count > size - i)
      return false;
    memset(sorted + i, b, count);
    i += count;

    values = ((values << 2) | shortValue) & 0xFF;
    lengths = (lengths << 1) & 0x0E;
    if (bits > 1)
      lengths |= 1;
    lastByte = b;
  }
  return true;
}

HRESULT CIron::Decode(CIn &in, COut &out)
{
  _st4 = in.BitsLe(1) != 0;
  _fancyMtf = in.BitsLe(1) != 0;
  UInt64 v;
  for (UInt32 &limit: _limits)
  {
    if (!in.ReadP2(v) || v > 31)
      return S_FALSE;
    limit = (UInt32)1 << v;
  }
  for (unsigned *shifts: { _byteShifts, _countShifts })
    for (unsigned i = 0; i < 3; i++)
    {
      if (!in.ReadP2(v) || v > 31)
        return S_FALSE;
      shifts[i] = (unsigned)v;
    }

  CByteBuffer sorted;
  CObjArray<UInt32> transform;
  size_t alloced = 0;
  while (!out.Full())
  {
    in.Align();
    if (in.BitsLe(1) != 0)
      break;    // the end
    UInt64 size64, first;
    if (!in.ReadP2(size64) || size64 > out.Rem())
      return S_FALSE;
    const size_t size = (size_t)size64;
    Byte *dest = out.Data + out.Pos;
    if (in.BitsLe(1) != 0)
    {
      in.Align();
      if (size > in.Rem())
        return S_FALSE;
      if (size != 0)
        memcpy(dest, in.Cur(), size);
      in.SkipBytes(size);
    }
    else
    {
      if (!in.ReadP2(first) || first >= size)
        return S_FALSE;
      in.Align();
      if (alloced < size)
      {
        alloced = 0;
        sorted.Alloc(size);
        transform.Alloc(size);
        alloced = size;
      }
      if (!Block(in, sorted, dest, size))
        return S_FALSE;
      if (!(_st4 ? UnsortSt4 : UnsortBwt)(dest, sorted, size, (size_t)first, transform))
        return S_FALSE;
    }
    out.Pos += size;
  }
  return S_OK;
}

}

static HRESULT Iron(CIn &in, COut &out)
{
  CIron *dec = new CIron;
  const HRESULT res = dec->Decode(in, out);
  delete dec;
  return res;
}

// ---------- Blend ----------

static HRESULT Blend(CIn &in, COut &out)
{
  while (!out.Full())
  {
    // a block: 77, the method, its size; what the last one didn't read of
    // its own end may come before
    if (in.Rem() < 6)
      break;
    const Byte *p = in.Cur();
    const size_t rem = in.Rem();
    size_t i = 0;
    for (;; i++)
    {
      if (i + 6 > rem)
        return S_FALSE;
      const Byte *b = p + i;
      if (b[0] != 0x77 || b[1] > 3)
        continue;
      const bool later = (b[2] == 0x77 && b[3] <= 3) || (b[3] == 0x77 && b[4] <= 3) || (b[4] == 0x77 && b[5] <= 3);
      if (!later || ((((UInt32)b[4] << 8) | b[5]) & 0x1FFF) == 0)
        break;
    }
    const unsigned method = p[i + 1];
    in.SkipBytes(i + 2);
    const UInt32 size = in.ReadBe32();
    if (size > out.Rem())
      return S_FALSE;
    COut part;
    part.Init(out.Data + out.Pos, size);
    HRESULT res = S_OK;
    switch (method)
    {
      case 0:
        if (size > in.Rem())
          return S_FALSE;
        if (size != 0)
          memcpy(part.Data, in.Cur(), size);
        in.SkipBytes(size);
        part.Pos = size;
        break;
      case 1: res = Darkhorse(in, part); break;
      case 2: res = Cyanide(in, part); break;
      default: res = Brimstone(in, part); break;
    }
    RINOK(res)
    out.Pos += part.Pos;
  }
  return S_OK;
}

// ---------- filters ----------

// The word list
extern "C" const Byte z7_sitx_english[];
#ifndef Z7QT_SITX_ENGLISH_FILE
#error Z7QT_SITX_ENGLISH_FILE is the path of SitxEnglish.ppmd (CMakeLists.txt)
#endif
__asm__(
  ".pushsection .rodata\n"
  ".globl z7_sitx_english\n"
  ".hidden z7_sitx_english\n"
  "z7_sitx_english:\n"
  ".incbin \"" Z7QT_SITX_ENGLISH_FILE "\"\n"
  ".popsection\n");

namespace {

const unsigned k_NumWords = 100366;
const size_t k_WordsPackSize = 325602;
const size_t k_WordsSize = 881863;
const UInt32 k_WordsCrc = 0xFB1DCFD5;

struct CByteInMem
{
  IByteIn vt;
  const Byte *Cur, *End;
};

Byte ReadByteMem(IByteInPtr pp)
{
  CByteInMem *p = Z7_CONTAINER_FROM_VTBL(pp, CByteInMem, vt);
  return p->Cur != p->End ? *p->Cur++ : 0;
}

class CWords
{
  CByteBuffer _data;
  CObjArray<UInt32> _starts;
  bool _ok;
public:
  CWords(): _ok(false)
  {
    CPpmd8 *ppmd = (CPpmd8 *)MyAlloc(sizeof(CPpmd8));
    if (!ppmd)
      throw CNewException();
    Ppmd8_Construct(ppmd);
    CByteInMem in;
    in.vt.Read = ReadByteMem;
    in.Cur = z7_sitx_english;
    in.End = in.Cur + k_WordsPackSize;
    if (Ppmd8_Alloc(ppmd, 16 << 20, &g_BigAlloc))
    {
      _data.Alloc(k_WordsSize);
      ppmd->Stream.In = &in.vt;
      size_t i = 0;
      if (Ppmd8_Init_RangeDec(ppmd))
      {
        Ppmd8_Init(ppmd, 16, PPMD8_RESTORE_METHOD_RESTART);
        for (; i < k_WordsSize; i++)
        {
          const int b = Ppmd8_DecodeSymbol(ppmd);
          if (b < 0)
            break;
          _data[i] = (Byte)b;
        }
      }
      _ok = i == k_WordsSize && CrcCalc(_data, k_WordsSize) == k_WordsCrc;
    }
    Ppmd8_Free(ppmd, &g_BigAlloc);
    MyFree(ppmd);
    if (!_ok)
      return;
    _starts.Alloc(k_NumWords + 1);
    unsigned n = 0;
    _starts[n++] = 0;
    for (size_t i = 0; i < k_WordsSize && n <= k_NumWords; i++)
      if (_data[i] == '\n')
        _starts[n++] = (UInt32)(i + 1);
    _ok = n == k_NumWords + 1;
  }
  bool IsOk() const { return _ok; }
  const Byte *Get(unsigned index, unsigned &len) const
  {
    len = _starts[index + 1] - _starts[index] - 1;
    return (const Byte *)_data + _starts[index];
  }
};

bool IsUpper(int c) { return c >= 'A' && c <= 'Z'; }
bool IsLower(int c) { return c >= 'a' && c <= 'z'; }

}

static HRESULT FilterEnglish(CIn &in, COut &out)
{
  static const CWords words;
  if (!words.IsOk())
    return E_FAIL;
  bool flip = true;     // the next letter changes its case: a sentence starts
  const int esc = in.ReadByte();
  const int plain = in.ReadByte();
  const int capital = in.ReadByte();
  const int upper = in.ReadByte();
  while (!out.Full())
  {
    if (in.AtEnd())
      return S_FALSE;
    int c = in.ReadByte();
    if (c == esc)
    {
      flip = false;
      out.Put(in.ReadByte());
    }
    else if (c == plain || c == capital || c == upper)
    {
      // the word's number, in letters
      unsigned index = 0;
      int after = -1;
      while (!in.AtEnd())
      {
        after = in.ReadByte();
        if (!IsUpper(after) && !IsLower(after))
          break;
        index = index * 52 + (unsigned)(IsUpper(after) ? after - 'A' + 27 : after - 'a' + 1);
        if (index >= k_NumWords)
          return S_FALSE;
        after = -1;
      }
      unsigned len;
      const Byte *word = words.Get(index, len);
      for (unsigned i = 0; i < len && !out.Full(); i++)
      {
        Byte b = word[i];
        if (c == upper || (c == capital && i == 0))
          b = (Byte)(b - 32);
        if (i == 0 && flip && (IsUpper(b) || IsLower(b)))
          b ^= 32;
        out.Put(b);
      }
      if (after == esc)
        after = in.ReadByte();
      if (after >= 0 && !out.Full())
        out.Put((Byte)after);
      flip = after == '.' || after == '?' || after == '!';
    }
    else
    {
      const int stored = c;
      if (flip && (IsUpper(c) || IsLower(c)))
        c ^= 32;
      if (stored == '.' || stored == '?' || stored == '!')
        flip = true;
      else if (stored != ' ' && stored != '\n' && stored != '\r' && stored != '\t')
        flip = false;
      out.Put((Byte)c);
    }
  }
  return S_OK;
}

// as BCJ x86 of LZMA's early versions
static void FilterX86(Byte *data, size_t size)
{
  static const Byte k_Allowed[8] = { 1, 1, 1, 0, 1, 0, 0, 0 };
  static const Byte k_Shifts[8] = { 24, 16, 8, 8, 0, 0, 0, 0 };
  Int64 lastHit = -6;
  unsigned mask = 0;
  for (size_t pos = 0; pos + 5 <= size;)
  {
    if ((data[pos] & 0xFE) != 0xE8)
    {
      pos++;
      continue;
    }
    const Int64 dist = (Int64)pos - lastHit;
    lastHit = (Int64)pos;
    if (dist > 5)
      mask = 0;
    else
      for (Int64 i = 0; i < dist; i++)
        mask = (mask & 0x77) << 1;
    Byte *p = data + pos + 1;
    if (p[3] != 0 && p[3] != 0xFF)
      mask |= 1;
    else if (k_Allowed[(mask >> 1) & 7] == 0 || (mask >> 1) > 0x0F)
      mask |= 0x11;
    else
    {
      UInt32 v = p[0] | ((UInt32)p[1] << 8) | ((UInt32)p[2] << 16) | ((UInt32)p[3] << 24);
      UInt32 rel = 0;
      for (unsigned i = 0; i < 16; i++)
      {
        rel = v - (UInt32)pos - 6;
        if (mask == 0)
          break;
        const unsigned shift = k_Shifts[(mask >> 1) & 7];
        const UInt32 b = (rel >> shift) & 0xFF;
        if (b != 0 && b != 0xFF)
          break;
        v = rel ^ (shift == 24 ? 0xFFFFFFFF : ((UInt32)1 << (shift + 8)) - 1);
      }
      rel &= 0x1FFFFFF;
      if (rel >= 0x1000000)
        rel |= 0xFF000000;
      for (unsigned i = 0; i < 4; i++)
        p[i] = (Byte)(rel >> (8 * i));
      mask = 0;
      pos += 4;
    }
    pos++;
  }
}

// ---------- all ----------

// fills (out), or less if the stream ends first
static HRESULT Unpack(Int64 method, CIn &in, COut &out)
{
  switch (method)
  {
    case -1:
    {
      const size_t n = in.Rem() < out.Rem() ? in.Rem() : out.Rem();
      if (n != 0)
        memcpy(out.Data + out.Pos, in.Cur(), n);
      out.Pos += n;
      return S_OK;
    }
    case kSitx_Brimstone: return Brimstone(in, out);
    case kSitx_Cyanide: return Cyanide(in, out);
    case kSitx_Darkhorse: return Darkhorse(in, out);
    case kSitx_Deflate: return Deflate(in, out);
    case kSitx_Blend: return Blend(in, out);
    case kSitx_Copy: Rc4Copy(in, out); return S_OK;
    case kSitx_Iron: return Iron(in, out);
    default: return E_NOTIMPL;
  }
}

HRESULT Sitx_Decode(Int64 method, Int64 filter, const Byte *src, size_t srcSize, Byte *dest, size_t destSize)
{
  if (filter != -1 && filter != kSitxFilter_English && filter != kSitxFilter_X86)
    return E_NOTIMPL;
  CIn in;
  in.Init(src, srcSize);
  COut out;
  if (filter == kSitxFilter_English)
  {
    // its size isn't stored. A byte takes two at most (a byte escaped, or
    // half of what a word's three digits stand for), and one word is over
    if (destSize > ((size_t)1 << 31))
      return E_NOTIMPL;
    CByteBuffer temp(destSize * 3 + 64);
    out.Init(temp, temp.Size());
    RINOK(Unpack(method, in, out))
    CIn in2;
    in2.Init(temp, out.Pos);
    out.Init(dest, destSize);
    return FilterEnglish(in2, out);
  }
  out.Init(dest, destSize);
  RINOK(Unpack(method, in, out))
  if (!out.Full())
    return S_FALSE;
  if (filter == kSitxFilter_X86)
    FilterX86(dest, destSize);
  return S_OK;
}

}}
