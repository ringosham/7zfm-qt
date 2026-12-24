// SitCodecs.cpp -- 7zfm-qt: the compression methods of StuffIt (.sit).
//
// After XADMaster (The Unarchiver) and, for methods 8 and 14, libxad.
// Copyright (c) 2017-present, MacPaw Way Ltd. All rights reserved.
// GNU Lesser General Public License 2.1 or later: see LICENSE.xadmaster.
//
//   0  stored             5  LZ77 + adaptive Huffman   13  LZ77 + Huffman
//   1  RLE                6  (not supported)           14  "installer"
//   2  LZW                8  LZMW                      15  "Arsenic": BWT
//   3  Huffman                                             + arithmetic

#include "SitCodecs.h"
#include "SitTables.h"

#include "C/7zCrc.h"

namespace NArchive {
namespace NStuffIt {

bool CIn::ReadP2(UInt64 &v)
{
  v = 0;
  unsigned n = 1;
  while (BitsLe(1) != 0)
    if (++n >= 64)
      return false;
  for (unsigned i = 0; n != 0; i++)
  {
    if (i >= 64 || Bad())
      return false;
    if (BitsLe(1) != 0)
    {
      n--;
      v |= (UInt64)1 << i;
    }
  }
  v--;
  return true;
}

// ---------- prefix codes ----------

bool CPrefixCode::Build(const Int32 *lens, unsigned num)
{
  memset(_count, 0, sizeof(_count));
  memset(_fast, 0, sizeof(_fast));
  _maxLen = 0;
  if (num > kMaxSyms)
    return false;
  for (unsigned i = 0; i < num; i++)
    if (lens[i] > 0 && lens[i] <= kMaxLen)
    {
      _count[lens[i]]++;
      if (_maxLen < (unsigned)lens[i])
        _maxLen = (unsigned)lens[i];
    }
  UInt64 code = 0;
  UInt16 start = 0;
  for (unsigned len = 1; len <= kMaxLen; len++)
  {
    _first[len] = (UInt32)code;
    _start[len] = start;
    start = (UInt16)(start + _count[len]);
    code += _count[len];
    if (code > ((UInt64)1 << len))
      return false;
    code <<= 1;
  }
  UInt16 next[kMaxLen + 1];
  memcpy(next, _start, sizeof(next));
  for (unsigned i = 0; i < num; i++)
  {
    if (lens[i] <= 0 || lens[i] > kMaxLen)
      continue;
    const unsigned len = (unsigned)lens[i];
    const unsigned k = next[len]++;
    _syms[k] = (UInt16)i;
    if (len <= kNumFastBits)
    {
      const UInt32 c = _first[len] + (k - _start[len]);
      UInt32 r = 0;
      for (unsigned b = 0; b < len; b++)
        r |= ((c >> b) & 1) << (len - 1 - b);
      for (; r < ((UInt32)1 << kNumFastBits); r += (UInt32)1 << len)
        _fast[r] = (UInt16)((i << 4) | len);
    }
  }
  return true;
}

bool CPrefixCode::Build(const Byte *lens, unsigned num)
{
  Int32 l[kMaxSyms];
  if (num > kMaxSyms)
    return false;
  for (unsigned i = 0; i < num; i++)
    l[i] = lens[i];
  return Build(l, num);
}

int CPrefixCode::DecodeLe(CIn &in) const
{
  const unsigned f = _fast[in.PeekLe(kNumFastBits)];
  if (f != 0)
  {
    in.SkipBits(f & 15);
    return (int)(f >> 4);
  }
  UInt32 code = 0;
  for (unsigned len = 1; len <= _maxLen; len++)
  {
    code = (code << 1) | in.BitsLe(1);
    const UInt32 k = code - _first[len];
    if (code >= _first[len] && k < _count[len])
      return _syms[_start[len] + k];
  }
  return -1;
}

int CPrefixCode::DecodeBe(CIn &in) const
{
  UInt32 code = 0;
  for (unsigned len = 1; len <= _maxLen; len++)
  {
    code = (code << 1) | in.BitsBe(1);
    const UInt32 k = code - _first[len];
    if (code >= _first[len] && k < _count[len])
      return _syms[_start[len] + k];
  }
  return -1;
}

// ---------- 1: RLE ----------

static bool Rle(CIn &in, COut &out)
{
  Byte last = 0;
  while (!out.Full())
  {
    if (in.AtEnd())
      return false;
    const Byte b = in.ReadByte();
    if (b != 0x90)
    {
      out.Put(last = b);
      continue;
    }
    unsigned n = in.ReadByte();
    if (n == 0)
      out.Put(last = 0x90);
    else if (n == 1)
      return false;
    else
      for (; n > 1 && !out.Full(); n--)
        out.Put(last);
  }
  return true;
}

// ---------- 2: LZW, as compress(1) with 14 bits ----------

static bool Lzw(CIn &in, COut &out)
{
  const unsigned kMaxSyms = 1 << 14;
  CObjArray<UInt16> parent(kMaxSyms);
  CObjArray<Byte> chr(kMaxSyms);
  CObjArray<Byte> stack(kMaxSyms);
  for (unsigned i = 0; i < 256; i++)
    chr[i] = (Byte)i;
  unsigned num = 257, bits = 9;
  int prev = -1;
  Byte prevFirst = 0;
  unsigned numRead = 0;   // since the last clear
  while (!out.Full())
  {
    if (in.AtEnd())
      return false;
    const unsigned sym = in.BitsLe(bits);
    numRead++;
    if (sym == 256)
    {
      // codes go in groups of 8, and the rest of the group is unused
      if ((numRead & 7) != 0)
        in.SkipBits(bits * (8 - (numRead & 7)));
      num = 257;
      bits = 9;
      prev = -1;
      numRead = 0;
      continue;
    }
    if (sym > num || (sym == num && prev < 0))
      return false;
    unsigned n = 0;
    unsigned s = sym;
    if (sym == num)
    {
      stack[n++] = prevFirst;
      s = (unsigned)prev;
    }
    while (s >= 256)
    {
      stack[n++] = chr[s];
      s = parent[s];
    }
    stack[n++] = (Byte)s;
    const Byte first = (Byte)s;
    if (prev >= 0 && num < kMaxSyms)
    {
      parent[num] = (UInt16)prev;
      chr[num] = first;
      num++;
      if (num < kMaxSyms && (num & (num - 1)) == 0)
        bits++;
    }
    prev = (int)sym;
    prevFirst = first;
    while (n != 0 && !out.Full())
      out.Put(stack[--n]);
  }
  return true;
}

// ---------- 3: Huffman, with the tree in front ----------

static bool Huffman(CIn &in, COut &out)
{
  // a node's two branches: the next node, or 0x8000 | the byte
  const unsigned kMaxNodes = 256;
  const UInt16 kNone = 0x7FFF;
  UInt16 tree[kMaxNodes][2];
  unsigned num = 0;
  if (in.BitsBe(1) != 0)
  {
    // one byte value: its code is empty
    const Byte b = (Byte)in.BitsBe(8);
    while (!out.Full())
      out.Put(b);
    return !in.Bad();
  }
  UInt16 path[kMaxNodes];
  unsigned depth = 0;
  path[depth++] = 0;
  tree[num][0] = tree[num][1] = kNone;
  num++;
  while (depth != 0)
  {
    UInt16 *node = tree[path[depth - 1]];
    const unsigned side = node[0] == kNone ? 0 : 1;
    if (side == 1 && node[1] != kNone)
    {
      depth--;
      continue;
    }
    if (in.BitsBe(1) != 0)
      node[side] = (UInt16)(0x8000 | in.BitsBe(8));
    else
    {
      // (no byte twice would mean at most 255 nodes)
      if (num == kMaxNodes || in.Bad())
        return false;
      node[side] = (UInt16)num;
      path[depth++] = (UInt16)num;
      tree[num][0] = tree[num][1] = kNone;
      num++;
    }
  }
  while (!out.Full())
  {
    unsigned n = 0;
    do
      n = tree[n][in.BitsBe(1)];
    while (n < 0x8000);
    out.Put((Byte)n);
    if (in.Bad())
      return false;
  }
  return true;
}

// ---------- 5: LZ77 with adaptive Huffman, as LHA's -lh1- ----------

namespace {

class CLzah
{
  enum { kNumLeaves = 314, kNumNodes = kNumLeaves * 2 - 1 };
  struct CNode
  {
    Int16 Left, Right, Parent;    // -1: none
    UInt16 Index;                 // in _order
    UInt32 Freq;
  };
  // branches first, then the leaves: symbol s is node kNumNodes - 1 - s
  CNode _nodes[kNumNodes];
  Int16 _order[kNumNodes];        // by falling frequency

  void Put(int index, int node)
  {
    _order[index] = (Int16)node;
    _nodes[node].Index = (UInt16)index;
  }
  void SetChildren(int node, int left, int right)
  {
    CNode &n = _nodes[node];
    n.Left = (Int16)left;
    n.Right = (Int16)right;
    _nodes[left].Parent = _nodes[right].Parent = (Int16)node;
    n.Freq = _nodes[left].Freq + _nodes[right].Freq;
  }
  void Rebuild();
  void Update(int node);
public:
  void Init();
  unsigned Decode(CIn &in);
};

void CLzah::Init()
{
  for (int i = 0; i < kNumNodes; i++)
  {
    CNode &n = _nodes[i];
    n.Left = n.Right = n.Parent = -1;
    n.Freq = 1;
    Put(i, i);
  }
  for (int i = kNumLeaves - 2; i >= 0; i--)
    SetChildren(i, 2 * i + 1, 2 * i + 2);
}

// halves the frequencies
void CLzah::Rebuild()
{
  int leaves[kNumLeaves];
  int n = 0;
  for (int i = 0; i < kNumNodes; i++)
  {
    CNode &node = _nodes[_order[i]];
    if (node.Left < 0)
    {
      node.Freq = (node.Freq + 1) / 2;
      leaves[n++] = _order[i];
    }
  }
  int leaf = kNumLeaves - 1;
  int branch = kNumLeaves - 2;
  int index = kNumNodes - 1;
  int pair = kNumNodes - 2;
  while (index >= 0)
  {
    while (index >= pair)
      Put(index--, leaves[leaf--]);
    const int b = branch--;
    SetChildren(b, _order[pair], _order[pair + 1]);
    while (leaf >= 0 && _nodes[leaves[leaf]].Freq <= _nodes[b].Freq)
      Put(index--, leaves[leaf--]);
    Put(index--, b);
    pair -= 2;
  }
  _nodes[_order[0]].Parent = -1;
}

void CLzah::Update(int node)
{
  if (_nodes[0].Freq == 0x8000)
    Rebuild();
  for (;;)
  {
    CNode &p = _nodes[node];
    p.Freq++;
    if (p.Parent < 0)
      break;
    const int from = p.Index;
    int to = from;
    while (to > 0 && _nodes[_order[to - 1]].Freq < p.Freq)
      to--;
    if (to < from)
    {
      const int other = _order[to];
      CNode &q = _nodes[other];
      Int16 &pLink = _nodes[p.Parent].Right == node ? _nodes[p.Parent].Right : _nodes[p.Parent].Left;
      Int16 &qLink = _nodes[q.Parent].Right == other ? _nodes[q.Parent].Right : _nodes[q.Parent].Left;
      pLink = (Int16)other;
      qLink = (Int16)node;
      const Int16 t = p.Parent;
      p.Parent = q.Parent;
      q.Parent = t;
      Put(from, other);
      Put(to, node);
    }
    node = p.Parent;
  }
}

unsigned CLzah::Decode(CIn &in)
{
  int node = 0;
  while (_nodes[node].Left >= 0)
    node = in.BitsBe(1) != 0 ? _nodes[node].Left : _nodes[node].Right;
  Update(node);
  return (unsigned)(kNumNodes - 1 - node);
}

}

static bool Lzah(CIn &in, COut &out)
{
  static const Byte k_Lens[64] =
  {
    3,4,4,4,5,5,5,5,5,5,5,5,6,6,6,6,
    6,6,6,6,6,6,6,6,7,7,7,7,7,7,7,7,
    7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,
    8,8,8,8,8,8,8,8,8,8,8,8,8,8,8,8
  };
  CPrefixCode dist;
  if (!dist.Build(k_Lens, 64))
    return false;
  // what a match finds before the start
  const unsigned kWindow = 4096;
  Byte init[kWindow];
  memset(init, 0, 18);
  Byte *p = init + 18;
  for (unsigned i = 0; i < 256; i++, p += 13)
    memset(p, (int)i, 13);
  for (unsigned i = 0; i < 256; i++)
    *p++ = (Byte)i;
  for (unsigned i = 0; i < 256; i++)
    *p++ = (Byte)(255 - i);
  memset(p, 0, 128);
  memset(p + 128, ' ', 128 - 18);

  CLzah tree;
  tree.Init();
  while (!out.Full())
  {
    const unsigned sym = tree.Decode(in);
    if (in.Bad())
      return false;
    if (sym < 256)
    {
      out.Put((Byte)sym);
      continue;
    }
    const int high = dist.DecodeBe(in);
    if (high < 0)
      return false;
    const unsigned offset = ((unsigned)high << 6) + in.BitsBe(6) + 1;
    for (unsigned n = sym - 256 + 3; n != 0 && !out.Full(); n--)
      out.Put(offset <= out.Pos ? out.Data[out.Pos - offset] : init[kWindow + out.Pos - offset]);
  }
  return true;
}

// ---------- 8: LZMW: each code adds the pair of it and the one before ----------

static bool Mw(CIn &in, COut &out)
{
  const unsigned kMaxCodes = 1 << 14;
  // code c (from 256) is dict[c - 1], then dict[c]
  CObjArray<UInt16> dict(kMaxCodes + 1);
  CObjArray<UInt16> stack(kMaxCodes + 1);
  while (!out.Full())
  {
    unsigned num = 256, limit = 512, bits = 9;
    bool first = true;
    for (;;)
    {
      if (in.AtEnd())
        return false;
      const unsigned code = in.BitsLe(bits);
      if (code >= num)
      {
        // (num) itself starts over
        if (code > num)
          return false;
        break;
      }
      if (first)
        dict[255] = (UInt16)code;
      else
      {
        if (num == kMaxCodes)
          return false;
        dict[num++] = (UInt16)code;
        if (num == limit)
        {
          limit <<= 1;
          bits++;
        }
      }
      first = false;
      unsigned n = 0;
      stack[n++] = (UInt16)code;
      while (n != 0 && !out.Full())
      {
        unsigned c = stack[--n];
        while (c >= 256)
        {
          stack[n++] = dict[c];
          c = dict[c - 1];
        }
        out.Put((Byte)c);
      }
      if (out.Full())
        return true;
    }
  }
  return true;
}

// ---------- 13: LZ77 with Huffman ----------

static bool ReadCode13(CIn &in, const Int16 *meta, unsigned num, CPrefixCode &code)
{
  Int32 lens[321];
  Int32 len = 0;
  for (unsigned i = 0; i < num; i++)
  {
    const Int16 m = meta[in.PeekLe(12)];
    if (m < 0 || in.Bad())
      return false;
    in.SkipBits((unsigned)m & 15);
    unsigned repeat = 0;
    const unsigned sym = (unsigned)m >> 4;
    switch (sym)
    {
      case 31: len = -1; break;
      case 32: len++; break;
      case 33: len--; break;
      case 34: repeat = in.BitsLe(1); break;
      case 35: repeat = in.BitsLe(3) + 2; break;
      case 36: repeat = in.BitsLe(6) + 10; break;
      default: len = (Int32)sym + 1; break;
    }
    for (; repeat != 0 && i < num; repeat--)
      lens[i++] = len;
    if (i < num)
      lens[i] = len;
  }
  return code.Build(lens, num);
}

static bool LzHuffman(CIn &in, COut &out)
{
  CPrefixCode codes[2], offsets;
  const unsigned head = in.ReadByte();
  const unsigned set = head >> 4;
  if (set == 0)
  {
    Int16 meta[1 << 12];
    memset(meta, -1, sizeof(meta));
    for (unsigned i = 0; i < 37; i++)
      for (unsigned c = k_Sit13_MetaCodes[i]; c < (1 << 12); c += 1u << k_Sit13_MetaLens[i])
        meta[c] = (Int16)((i << 4) | k_Sit13_MetaLens[i]);
    if (!ReadCode13(in, meta, 321, codes[0]))
      return false;
    if ((head & 8) != 0)
      codes[1] = codes[0];
    else if (!ReadCode13(in, meta, 321, codes[1]))
      return false;
    if (!ReadCode13(in, meta, (head & 7) + 10, offsets))
      return false;
  }
  else if (set <= 5)
  {
    if (!codes[0].Build(k_Sit13_First[set - 1], 321)
        || !codes[1].Build(k_Sit13_Second[set - 1], 321)
        || !offsets.Build(k_Sit13_Offset[set - 1], k_Sit13_OffsetSize[set - 1]))
      return false;
  }
  else
    return false;

  // the second code follows a match
  unsigned cur = 0;
  while (!out.Full())
  {
    const int sym = codes[cur].DecodeLe(in);
    if (sym < 0 || in.Bad())
      return false;
    if (sym < 0x100)
    {
      out.Put((Byte)sym);
      cur = 0;
      continue;
    }
    cur = 1;
    UInt32 len;
    if (sym < 0x13E)
      len = (UInt32)sym - 0x100 + 3;
    else if (sym == 0x13E)
      len = in.BitsLe(10) + 65;
    else if (sym == 0x13F)
      len = in.BitsLe(15) + 65;
    else
      return false;   // the end
    const int bits = offsets.DecodeLe(in);
    if (bits < 0)
      return false;
    UInt32 offset = (UInt32)bits + 1;
    if (bits >= 2)
      offset = ((UInt32)1 << (bits - 1)) + in.BitsLe((unsigned)bits - 1) + 1;
    out.Match(offset, len);
  }
  return true;
}

// ---------- 14: "installer": LZ77 with Huffman, in blocks ----------

// Sorts by length. StuffIt's own, which is not stable: the order it leaves
// equal lengths in is the order of their codes
static void Sort14(Byte *lens, UInt16 *syms, unsigned first, unsigned last)
{
  #define SWAP14(a, b) { const Byte tl = lens[a]; lens[a] = lens[b]; lens[b] = tl; \
      const UInt16 ts = syms[a]; syms[a] = syms[b]; syms[b] = ts; }
  while (last - first > 1 && last > first)
  {
    unsigned i = first, j = last;
    do
    {
      while (++i < last && lens[first] > lens[i]) {}
      while (--j > first && lens[first] < lens[j]) {}
      if (j > i)
        SWAP14(i, j)
    }
    while (j > i);
    if (first != j)
    {
      SWAP14(first, j)
      i = j + 1;
      if (last - i <= j - first)
      {
        Sort14(lens, syms, i, last);
        last = j;
      }
      else
      {
        Sort14(lens, syms, first, j);
        first = i;
      }
    }
    else
      first++;
  }
  #undef SWAP14
}

namespace {

// a code whose symbols are renumbered by Sort14
struct CCode14
{
  CPrefixCode Code;
  UInt16 Syms[308];

  int Decode(CIn &in) const
  {
    const int k = Code.DecodeLe(in);
    return k < 0 ? k : Syms[k];
  }
  bool Read(CIn &in, unsigned num, unsigned depth);
};

}

bool CCode14::Read(CIn &in, unsigned num, unsigned depth)
{
  const bool hasZero = in.BitsLe(1) != 0;
  const unsigned width = in.BitsLe(2) + 2;
  const unsigned base = in.BitsLe(3) + 1;
  const int range = 1 << width;
  const int zero = hasZero ? range - 2 : -1;
  const bool nested = (in.BitsLe(2) & 1) != 0;
  if (depth > 4)
    return false;
  CCode14 *code = nested ? new CCode14 : NULL;
  Byte lens[308];
  bool ok = !nested || code->Read(in, (unsigned)range, depth + 1);
  for (unsigned i = 0; ok && i < num;)
  {
    int v = nested ? code->Decode(in) : (int)in.BitsLe(width);
    if (v < 0 || in.Bad())
      ok = false;
    else if (v == zero)
      lens[i++] = 0;
    else if (v == range - 1)
    {
      v = nested ? code->Decode(in) : (int)in.BitsLe(width);
      if (v < 0 || i == 0 || (unsigned)v + 3 > num - i)
        ok = false;
      else
        for (v += 3; v != 0; v--, i++)
          lens[i] = lens[i - 1];
    }
    else
      lens[i++] = (Byte)((unsigned)v + base);
  }
  delete code;
  if (!ok)
    return false;
  for (unsigned i = 0; i < num; i++)
    Syms[i] = (UInt16)i;
  Sort14(lens, Syms, 0, num);
  in.Align();
  return lens[num - 1] <= 32 && Code.Build(lens, num);
}

static bool Installer(CIn &in, COut &out)
{
  CObjArray<CCode14> codes(2);
  UInt32 lenBase[52], distBase[75];
  Byte lenBits[52], distBits[75];
  UInt32 k = 4;
  for (unsigned i = 0; i < 52; i++)
  {
    lenBase[i] = k;
    lenBits[i] = (Byte)(i >= 4 ? (i - 4) >> 2 : 0);
    k += (UInt32)1 << lenBits[i];
  }
  k = 1;
  for (unsigned i = 0; i < 75; i++)
  {
    distBase[i] = k;
    distBits[i] = (Byte)(i >= 3 ? (i - 3) >> 2 : 0);
    k += (UInt32)1 << distBits[i];
  }
  const UInt32 kWindow = 1 << 18;
  for (unsigned numBlocks = in.BitsLe(16); numBlocks != 0 && !out.Full(); numBlocks--)
  {
    in.SkipBits(32);    // the block's packed size
    UInt32 n = in.BitsLe(16);
    n |= in.BitsLe(16) << 16;
    if (!codes[0].Read(in, 308, 0) || !codes[1].Read(in, 75, 0))
      return false;
    while (n != 0 && !out.Full())
    {
      int sym = codes[0].Decode(in);
      if (sym < 0 || in.Bad())
        return false;
      if (sym < 0x100)
      {
        out.Put((Byte)sym);
        n--;
        continue;
      }
      sym -= 0x100;
      const UInt32 len = lenBase[sym] + in.BitsLe(lenBits[sym]);
      sym = codes[1].Decode(in);
      if (sym < 0 || len > n)
        return false;
      const UInt32 dist = distBase[sym] + in.BitsLe(distBits[sym]);
      out.Match(((dist - 1) & (kWindow - 1)) + 1, len);
      n -= len;
    }
    in.Align();
  }
  return out.Full();
}

// ---------- 15: "Arsenic": BWT, MTF, arithmetic coding ----------

namespace {

struct CArsModel
{
  UInt32 Total;
  UInt32 Increment;
  UInt32 Limit;
  unsigned Num;
  unsigned First;
  UInt32 Freqs[128];

  void Init(unsigned first, unsigned last, UInt32 increment, UInt32 limit)
  {
    First = first;
    Num = last - first + 1;
    Increment = increment;
    Limit = limit;
    Reset();
  }
  void Reset()
  {
    Total = Increment * Num;
    for (unsigned i = 0; i < Num; i++)
      Freqs[i] = Increment;
  }
};

class CArsDecoder
{
  enum { kNumBits = 26 };
  UInt32 _range;
  UInt32 _code;
public:
  CIn In;

  void Init()
  {
    _range = (UInt32)1 << (kNumBits - 1);
    _code = In.BitsBe(kNumBits / 2);
    _code = (_code << (kNumBits / 2)) | In.BitsBe(kNumBits / 2);
  }
  unsigned Symbol(CArsModel &m)
  {
    const UInt32 unit = _range / m.Total;
    const UInt32 freq = _code / unit;
    UInt32 low = 0;
    unsigned n;
    for (n = 0; n < m.Num - 1; n++)
    {
      if (low + m.Freqs[n] > freq)
        break;
      low += m.Freqs[n];
    }
    const UInt32 size = m.Freqs[n];
    _code -= unit * low;
    if (low + size == m.Total)
      _range -= unit * low;
    else
      _range = unit * size;
    while (_range <= ((UInt32)1 << (kNumBits - 2)))
    {
      _range <<= 1;
      _code = (_code << 1) | In.BitsBe(1);
    }

    m.Freqs[n] += m.Increment;
    m.Total += m.Increment;
    if (m.Total > m.Limit)
    {
      m.Total = 0;
      for (unsigned i = 0; i < m.Num; i++)
      {
        m.Freqs[i] = (m.Freqs[i] + 1) >> 1;
        m.Total += m.Freqs[i];
      }
    }
    return n + m.First;
  }
  UInt32 Bits(CArsModel &m, unsigned n)
  {
    UInt32 v = 0;
    for (unsigned i = 0; i < n; i++)
      if (Symbol(m) != 0)
        v |= (UInt32)1 << i;
    return v;
  }
};

}

static HRESULT Arsenic(const CIn &src, COut &out)
{
  CArsDecoder dec;
  dec.In = src;
  dec.Init();
  CArsModel initial, selector, mtfs[7];
  initial.Init(0, 1, 1, 256);
  selector.Init(0, 10, 8, 1024);
  mtfs[0].Init(2, 3, 8, 1024);
  mtfs[1].Init(4, 7, 4, 1024);
  mtfs[2].Init(8, 15, 4, 1024);
  mtfs[3].Init(16, 31, 4, 1024);
  mtfs[4].Init(32, 63, 2, 1024);
  mtfs[5].Init(64, 127, 2, 1024);
  mtfs[6].Init(128, 255, 1, 1024);
  if (dec.Bits(initial, 8) != 'A' || dec.Bits(initial, 8) != 's')
    return S_FALSE;
  const unsigned blockBits = dec.Bits(initial, 4) + 9;
  const size_t blockSize = (size_t)1 << blockBits;
  CByteBuffer block(blockSize);
  CObjArray<UInt32> transform(blockSize);
  UInt32 crc = CRC_INIT_VAL;
  bool end = dec.Symbol(initial) != 0;
  while (!out.Full())
  {
    if (end)
      return S_FALSE;
    Byte table[256];
    for (unsigned i = 0; i < 256; i++)
      table[i] = (Byte)i;
    const bool randomized = dec.Symbol(initial) != 0;
    size_t index = dec.Bits(initial, blockBits);
    size_t num = 0;
    for (;;)
    {
      if (dec.In.Bad())
        return S_FALSE;
      unsigned sel = dec.Symbol(selector);
      if (sel < 2)
      {
        // a run of the front byte: its length in base 2 with digits 1 and 2
        size_t state = 1, zeros = 0;
        while (sel < 2)
        {
          zeros += state << sel;
          state <<= 1;
          if (zeros > blockSize - num)
            return S_FALSE;
          sel = dec.Symbol(selector);
        }
        memset((Byte *)block + num, table[0], zeros);
        num += zeros;
      }
      if (sel == 10)
        break;
      const unsigned sym = sel == 2 ? 1 : dec.Symbol(mtfs[sel - 3]);
      if (num >= blockSize)
        return S_FALSE;
      const Byte b = table[sym];
      memmove(table + 1, table, sym);
      table[0] = b;
      block[num++] = b;
    }
    if (index >= num)
      return S_FALSE;
    selector.Reset();
    for (CArsModel &m: mtfs)
      m.Reset();
    UInt32 storedCrc = 0;
    if (dec.Symbol(initial) != 0)
    {
      storedCrc = dec.Bits(initial, 32);
      end = true;
    }

    size_t counts[256];
    memset(counts, 0, sizeof(counts));
    for (size_t i = 0; i < num; i++)
      counts[block[i]]++;
    size_t total = 0;
    for (unsigned i = 0; i < 256; i++)
    {
      const size_t c = counts[i];
      counts[i] = total;
      total += c;
    }
    for (size_t i = 0; i < num; i++)
      transform[counts[block[i]]++] = (UInt32)i;

    // after four equal bytes, a count of more
    const size_t startPos = out.Pos;
    unsigned run = 0;
    Byte last = 0;
    unsigned rand = 0;
    size_t nextRand = k_ArsenicRandom[0];
    for (size_t i = 0; i < num && !out.Full(); i++)
    {
      index = transform[index];
      Byte b = block[index];
      if (randomized && nextRand == i)
      {
        b ^= 1;
        rand = (rand + 1) & 255;
        nextRand += k_ArsenicRandom[rand];
      }
      if (run == 4)
      {
        run = 0;
        for (unsigned n = b; n != 0 && !out.Full(); n--)
          out.Put(last);
        continue;
      }
      if (b == last)
        run++;
      else
      {
        run = 1;
        last = b;
      }
      out.Put(b);
    }
    crc = CrcUpdate(crc, out.Data + startPos, out.Pos - startPos);
    if (out.Full())
      return (end && storedCrc == CRC_GET_DIGEST(crc)) ? S_OK : S_FALSE;
  }
  return S_OK;
}

// ---------- all ----------

const char *Sit_MethodName(unsigned method)
{
  switch (method)
  {
    case kSit_Copy: return "Copy";
    case kSit_Rle: return "RLE";
    case kSit_Lzw: return "LZW";
    case kSit_Huffman: return "Huffman";
    case kSit_Lzah: return "LZAH";
    case kSit_FixedHuffman: return "FixedHuffman";
    case kSit_Mw: return "LZMW";
    case kSit_LzHuffman: return "LZHuffman";
    case kSit_Installer: return "Installer";
    case kSit_Arsenic: return "Arsenic";
    default: return NULL;
  }
}

HRESULT Sit_Decode(unsigned method, const Byte *src, size_t srcSize, Byte *dest, size_t destSize)
{
  CIn in;
  in.Init(src, srcSize);
  COut out;
  out.Init(dest, destSize);
  bool ok;
  switch (method)
  {
    case kSit_Copy:
      if (srcSize < destSize)
        return S_FALSE;
      if (destSize != 0)
        memcpy(dest, src, destSize);
      return S_OK;
    case kSit_Rle: ok = Rle(in, out); break;
    case kSit_Lzw: ok = Lzw(in, out); break;
    case kSit_Huffman: ok = Huffman(in, out); break;
    case kSit_Lzah: ok = Lzah(in, out); break;
    case kSit_Mw: ok = Mw(in, out); break;
    case kSit_LzHuffman: ok = LzHuffman(in, out); break;
    case kSit_Installer: ok = Installer(in, out); break;
    case kSit_Arsenic: return Arsenic(in, out);
    default: return E_NOTIMPL;
  }
  return ok ? S_OK : S_FALSE;
}

}}
