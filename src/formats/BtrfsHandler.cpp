// BtrfsHandler.cpp -- 7zfm-qt: Btrfs volumes, read only, from one device or
// an image of it. Written from btrfs-progs' on-disk format documentation and
// after Haiku's driver (MIT license, see LICENSE.haiku-btrfs), and checked
// against volumes made by Linux.
//
// The volume shows as its top level does when mounted (subvolid=5): the
// subvolumes and snapshots are folders where they are. A snapshot repeats
// the whole tree of files, so the older ones are left empty once there are
// too many files to list (ChooseSubvolumes).
//
// Checksums are always checked, the data's too, and the second copy is read
// where there is one (DUP, or RAID1 on this device). Of a volume on several
// devices, what is only on the others gives "unavailable data".
//
// The file trees are read whole when the volume opens; the map of a file's
// extents only when the file is read (LoadPieces).

#include "Common/ComTry.h"
#include "Common/IntToString.h"
#include "Common/MyBuffer.h"

#include "Windows/PropVariantUtils.h"
#include "Windows/TimeUtils.h"

#include "7zip/Common/RegisterArc.h"
#include "7zip/Common/StreamUtils.h"

#include "C/Sha256.h"
#include "C/Xxh64.h"

#include "common/ItemArchive.h"

#include <zlib.h>
#include <zstd.h>

#include <algorithm>
#include <functional>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

using namespace NWindows;

namespace NArchive {

namespace NSquashfs {
HRESULT LzoDecode(Byte *dest, SizeT *destLen, const Byte *src, SizeT *srcLen);
}

namespace NBtrfs {

using namespace NItemArc;

static const UInt32 kSuperOffset = 1 << 16;
static const UInt32 kSuperSize = 1 << 12;
static const UInt64 kSuperCopies[] = { (UInt64)1 << 26, (UInt64)1 << 38 };
static const unsigned kMagicOffset = 0x40;
static const Byte k_Signature[] = { '_', 'B', 'H', 'R', 'f', 'S', '_', 'M' };

static const unsigned kCsumFieldSize = 32;
static const unsigned kNodeHeaderSize = 101;
static const unsigned kKeySize = 17;
static const unsigned kLeafItemSize = kKeySize + 8;
static const unsigned kNodePtrSize = kKeySize + 16;
static const unsigned kMaxLevel = 7;

// features that change how the volume is read, all but the ones below
enum
{
  kIncompat_ExtentTreeV2 = 1 << 13,
  kIncompat_RaidStripeTree = 1 << 14,
  kIncompat_SimpleQuota = 1 << 16,
  kIncompat_Known = ((1 << 13) - 1) | kIncompat_SimpleQuota
};

enum
{
  kCsum_Crc32c,
  kCsum_Xxh64,
  kCsum_Sha256,
  kCsum_Blake2b
};
static const unsigned k_CsumSizes[] = { 4, 8, 32, 32 };

// tree ids
static const UInt64 kTree_Fs = 5;
static const UInt64 kTree_Csum = 7;
static const UInt64 kFirstFreeId = 256;
static const UInt64 kLastFreeId = (UInt64)0 - 256;
static const UInt64 kExtentCsumId = (UInt64)0 - 10;

// key types
enum
{
  kType_InodeItem = 1,
  kType_InodeRef = 12,
  kType_DirIndex = 96,
  kType_ExtentData = 108,
  kType_ExtentCsum = 128,
  kType_RootItem = 132,
  kType_RootRef = 156,
  kType_ChunkItem = 228
};

// chunk profiles; none of them: one copy on one device
enum
{
  kRaid_0 = 1 << 3,
  kRaid_1 = 1 << 4,
  kRaid_Dup = 1 << 5,
  kRaid_10 = 1 << 6,
  kRaid_5 = 1 << 7,
  kRaid_6 = 1 << 8,
  kRaid_1C3 = 1 << 9,
  kRaid_1C4 = 1 << 10
};

enum { kExtent_Inline, kExtent_Regular, kExtent_Prealloc };
enum { kCompr_None, kCompr_Zlib, kCompr_Lzo, kCompr_Zstd, kCompr_NumMax };
static const unsigned kExtentHeaderSize = 21;
static const unsigned kExtentSize = 53;

static const UInt64 kRootFlag_ReadOnly = 1;

// Btrfs compresses 128 KB at a time: anything much larger is broken
static const UInt64 kMaxCompressed = 1 << 24;
static const UInt64 kMaxFileSize = (UInt64)1 << 60;
static const unsigned kMaxPathLen = 1 << 13;
static const unsigned kMaxDepth = 1 << 10;
// of the snapshots that are listed (ChooseSubvolumes)
static const unsigned kMaxItems = 2000000;

// CPiece::Stream
enum { kStream_Image, kStream_Data };

static const UInt32 S_IFMT_ = 0xF000, S_IFDIR_ = 0x4000, S_IFREG_ = 0x8000, S_IFLNK_ = 0xA000;

// ---------- checksums ----------

struct CCrc32cTable
{
  UInt32 T[8][256];
  CCrc32cTable()
  {
    for (unsigned i = 0; i < 256; i++)
    {
      UInt32 r = i;
      for (unsigned k = 0; k < 8; k++)
        r = (r >> 1) ^ (0x82F63B78 & ((UInt32)0 - (r & 1)));
      T[0][i] = r;
    }
    for (unsigned i = 0; i < 256; i++)
      for (unsigned k = 1; k < 8; k++)
        T[k][i] = (T[k - 1][i] >> 8) ^ T[0][T[k - 1][i] & 0xFF];
  }
};

static UInt32 Crc32c_Table(UInt32 crc, const Byte *p, size_t size)
{
  static const CCrc32cTable t;
  for (; size >= 8; size -= 8, p += 8)
  {
    const UInt32 a = crc ^ GetUi32(p);
    const UInt32 b = GetUi32(p + 4);
    crc = t.T[7][a & 0xFF] ^ t.T[6][(a >> 8) & 0xFF] ^ t.T[5][(a >> 16) & 0xFF] ^ t.T[4][a >> 24]
        ^ t.T[3][b & 0xFF] ^ t.T[2][(b >> 8) & 0xFF] ^ t.T[1][(b >> 16) & 0xFF] ^ t.T[0][b >> 24];
  }
  for (; size != 0; size--)
    crc = t.T[0][(crc ^ *p++) & 0xFF] ^ (crc >> 8);
  return crc;
}

#if defined(__x86_64__) && defined(__GNUC__)
__attribute__((target("sse4.2")))
static UInt32 Crc32c_Hw(UInt32 crc, const Byte *p, size_t size)
{
  UInt64 c = crc;
  for (; size >= 8; size -= 8, p += 8)
  {
    UInt64 v;
    memcpy(&v, p, 8);
    c = __builtin_ia32_crc32di(c, v);
  }
  crc = (UInt32)c;
  for (; size != 0; size--)
    crc = __builtin_ia32_crc32qi(crc, *p++);
  return crc;
}
#endif

static UInt32 Crc32c(const Byte *p, size_t size)
{
#if defined(__x86_64__) && defined(__GNUC__)
  static const bool hw = __builtin_cpu_supports("sse4.2");
  if (hw)
    return ~Crc32c_Hw(0xFFFFFFFF, p, size);
#endif
  return ~Crc32c_Table(0xFFFFFFFF, p, size);
}

// BLAKE2b with a 32-byte digest and no key (RFC 7693)
static void Blake2b_256(const Byte *p, size_t size, Byte *digest)
{
  static const UInt64 k_IV[8] =
  {
    0x6A09E667F3BCC908, 0xBB67AE8584CAA73B, 0x3C6EF372FE94F82B, 0xA54FF53A5F1D36F1,
    0x510E527FADE682D1, 0x9B05688C2B3E6C1F, 0x1F83D9ABFB41BD6B, 0x5BE0CD19137E2179
  };
  static const Byte k_Sigma[10][16] =
  {
    {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
    { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 },
    { 11,  8, 12,  0,  5,  2, 15, 13, 10, 14,  3,  6,  7,  1,  9,  4 },
    {  7,  9,  3,  1, 13, 12, 11, 14,  2,  6,  5, 10,  4,  0, 15,  8 },
    {  9,  0,  5,  7,  2,  4, 10, 15, 14,  1, 11, 12,  6,  8,  3, 13 },
    {  2, 12,  6, 10,  0, 11,  8,  3,  4, 13,  7,  5, 15, 14,  1,  9 },
    { 12,  5,  1, 15, 14, 13,  4, 10,  0,  7,  6,  3,  9,  2,  8, 11 },
    { 13, 11,  7, 14, 12,  1,  3,  9,  5,  0, 15,  4,  8,  6,  2, 10 },
    {  6, 15, 14,  9, 11,  3,  0,  8, 12,  2, 13,  7,  1,  4, 10,  5 },
    { 10,  2,  8,  4,  7,  6,  1,  5, 15, 11,  9, 14,  3, 12, 13,  0 }
  };
  UInt64 h[8];
  memcpy(h, k_IV, sizeof(h));
  h[0] ^= 0x01010000 ^ 32;
  UInt64 count = 0;
  for (;;)
  {
    Byte block[128];
    const bool last = size <= 128;
    const size_t n = last ? size : 128;
    memcpy(block, p, n);
    memset(block + n, 0, 128 - n);
    p += n;
    size -= n;
    count += n;
    UInt64 m[16], v[16];
    for (unsigned i = 0; i < 16; i++)
      m[i] = GetUi64(block + i * 8);
    for (unsigned i = 0; i < 8; i++)
    {
      v[i] = h[i];
      v[i + 8] = k_IV[i];
    }
    v[12] ^= count;
    if (last)
      v[14] = ~v[14];
    #define B2_ROTR(x, k) (((x) >> (k)) | ((x) << (64 - (k))))
    #define B2_G(a, b, c, d, x, y) \
        a += b + (x); d = B2_ROTR(d ^ a, 32); c += d; b = B2_ROTR(b ^ c, 24); \
        a += b + (y); d = B2_ROTR(d ^ a, 16); c += d; b = B2_ROTR(b ^ c, 63);
    for (unsigned r = 0; r < 12; r++)
    {
      const Byte *s = k_Sigma[r % 10];
      B2_G(v[0], v[4], v[ 8], v[12], m[s[ 0]], m[s[ 1]])
      B2_G(v[1], v[5], v[ 9], v[13], m[s[ 2]], m[s[ 3]])
      B2_G(v[2], v[6], v[10], v[14], m[s[ 4]], m[s[ 5]])
      B2_G(v[3], v[7], v[11], v[15], m[s[ 6]], m[s[ 7]])
      B2_G(v[0], v[5], v[10], v[15], m[s[ 8]], m[s[ 9]])
      B2_G(v[1], v[6], v[11], v[12], m[s[10]], m[s[11]])
      B2_G(v[2], v[7], v[ 8], v[13], m[s[12]], m[s[13]])
      B2_G(v[3], v[4], v[ 9], v[14], m[s[14]], m[s[15]])
    }
    #undef B2_G
    #undef B2_ROTR
    for (unsigned i = 0; i < 8; i++)
      h[i] ^= v[i] ^ v[i + 8];
    if (last)
      break;
  }
  for (unsigned i = 0; i < 32; i++)
    digest[i] = (Byte)(h[i / 8] >> (8 * (i % 8)));
}

static bool CheckCsum(unsigned type, const Byte *p, size_t size, const Byte *expected)
{
  Byte digest[32];
  switch (type)
  {
    case kCsum_Crc32c:
      return Crc32c(p, size) == GetUi32(expected);
    case kCsum_Xxh64:
    {
      CXxh64 x;
      Xxh64_Init(&x);
      Xxh64_Update(&x, p, size);
      return Xxh64_Digest(&x) == GetUi64(expected);
    }
    case kCsum_Sha256:
    {
      CSha256 sha;
      Sha256_Init(&sha);
      Sha256_Update(&sha, p, size);
      Sha256_Final(&sha, digest);
      break;
    }
    default:
      Blake2b_256(p, size, digest);
      break;
  }
  return memcmp(digest, expected, sizeof(digest)) == 0;
}

// ---------- structures ----------

struct CKey
{
  UInt64 Id;
  Byte Type;
  UInt64 Offset;

  CKey(): Id(0), Type(0), Offset(0) {}
  CKey(UInt64 id, Byte type, UInt64 offset): Id(id), Type(type), Offset(offset) {}
  explicit CKey(const Byte *p): Id(GetUi64(p)), Type(p[8]), Offset(GetUi64(p + 9)) {}

  bool operator<(const CKey &a) const
  {
    if (Id != a.Id)
      return Id < a.Id;
    if (Type != a.Type)
      return Type < a.Type;
    return Offset < a.Offset;
  }
  bool operator==(const CKey &a) const { return Id == a.Id && Type == a.Type && Offset == a.Offset; }
};

static const CKey kMaxKey(~(UInt64)0, 0xFF, ~(UInt64)0);

// where a tree's node is, and what must be there
struct CNodeRef
{
  UInt64 Addr;
  UInt64 Gen;
  unsigned Level;
  bool HasKey;      // the node's first key is Key
  CKey Key;

  CNodeRef(): Addr(0), Gen(0), Level(0), HasKey(false) {}
};

struct CStripe
{
  UInt64 Device;
  UInt64 Offset;
};

// a range of logical addresses, and where it is on the devices
struct CChunk
{
  UInt64 Start;
  UInt64 Size;
  UInt64 StripeSize;
  UInt64 Type;
  unsigned SubStripes;
  std::vector<CStripe> Stripes;

  bool operator<(const CChunk &a) const { return Start < a.Start; }
  unsigned NumCopies() const
  {
    if (Type & (kRaid_1 | kRaid_Dup | kRaid_1C3 | kRaid_1C4))
      return (unsigned)Stripes.size();
    return (Type & kRaid_10) ? SubStripes : 1;
  }
};

struct CSubvol
{
  UInt64 Id;
  CNodeRef Root;
  UInt64 BytesUsed;
  UInt64 Flags;
  UInt64 RootDir;
  UInt64 Parent;            // the tree it is in; 0: nowhere
  UInt64 ParentDir;
  AString Name;
  Byte Uuid[16];
  Byte ParentUuid[16];      // of what it is a snapshot of; zeros: nothing
  UString Prefix;           // of the items' paths
  enum { kPrefix_No, kPrefix_Busy, kPrefix_Yes, kPrefix_Bad } PrefixState;

  bool HasUuid() const { return HasBytes(Uuid); }
  bool IsSnapshot() const { return HasBytes(ParentUuid); }
  static bool HasBytes(const Byte *p)
  {
    for (unsigned i = 0; i < 16; i++)
      if (p[i] != 0)
        return true;
    return false;
  }
};

struct CTime
{
  Int64 Sec;
  UInt32 Ns;

  void Parse(const Byte *p) { Sec = (Int64)GetUi64(p); Ns = GetUi32(p + 8); }
  void ToFileTime(FILETIME &ft) const
  {
    NTime::UnixTime64_To_FileTime(Sec, ft);
    const UInt64 v = (((UInt64)ft.dwHighDateTime << 32) | ft.dwLowDateTime) + (Ns < 1000000000 ? Ns / 100 : 0);
    ft.dwLowDateTime = (DWORD)v;
    ft.dwHighDateTime = (DWORD)(v >> 32);
  }
};

struct CInode
{
  UInt64 Id;
  UInt64 Size;
  UInt64 PackSize;
  CTime ATime;
  CTime CTime_;
  CTime MTime;
  CTime OTime;        // when it was made
  UInt32 Mode;
  UInt32 Uid;
  UInt32 Gid;
  UInt32 NumLinks;
  UInt32 Subvol;      // index in _subvols
  Byte Methods;       // a bit for each kCompr_*
  bool Seen;          // a folder that was listed

  bool IsDir() const { return (Mode & S_IFMT_) == S_IFDIR_; }
  bool IsLink() const { return (Mode & S_IFMT_) == S_IFLNK_; }
  bool HasData() const { return IsLink() || (Mode & S_IFMT_) == S_IFREG_; }
};

struct CDirEntry
{
  UInt64 Dir;
  UInt64 Child;
  size_t Name;        // in CTreeFiles::Names
  UInt32 NameLen;
  bool IsSubvol;
};

struct CLinkTarget
{
  UInt64 Id;
  size_t Pos;         // in CTreeFiles::Names
  UInt32 Len;
};

// what one pass over a file tree finds, in the tree's order (by inode)
struct CTreeFiles
{
  std::vector<CInode> Inodes;
  std::vector<CDirEntry> Entries;
  std::vector<CLinkTarget> Links;
  std::string Names;
};

typedef std::function<HRESULT(const CKey &key, const Byte *data, UInt32 size)> CItemFunc;

class CHandler;

// The volume's logical addresses as a stream, with the checksums checked
class CDataStream Z7_final:
  public IInStream,
  public CMyUnknownImp
{
  Z7_IFACES_IMP_UNK_2(ISequentialInStream, IInStream)
  CHandler *_h;         // it owns this stream
  UInt64 _pos;
  // the last parts read
  struct CWindow
  {
    UInt64 Start;
    UInt32 LastUse;     // 0: none
    CByteBuffer Data;
    std::vector<HRESULT> States;    // of each sector
  };
  enum { kNumWindows = 8 };
  CWindow _windows[kNumWindows];
  UInt32 _useCount;
public:
  CDataStream(CHandler *h): _h(h), _pos(0), _useCount(0)
  {
    for (CWindow &w: _windows)
      w.LastUse = 0;
  }
};

class CHandler Z7_final: public CHandlerBase
{
  friend class CDataStream;

  std::vector<CChunk> _chunks;        // sorted
  std::vector<CSubvol> _subvols;      // sorted by Id
  std::vector<CInode> _inodes;        // CItem::Aux is an index
  CNodeRef _csumRoot;
  bool _hasCsums;
  UInt64 _fileSize;
  UInt64 _device;
  UInt32 _sectorSize;
  UInt32 _nodeSize;
  unsigned _csumType;
  bool _damaged;

  // nodes that searches went through
  struct CCachedNode
  {
    UInt64 Addr;
    CByteBuffer Data;
  };
  enum { kNumCachedNodes = 64 };
  CCachedNode _nodes[kNumCachedNodes];

  const CChunk *FindChunk(UInt64 addr) const;
  bool Map(const CChunk &chunk, UInt64 addr, unsigned copy, UInt64 &pos, UInt64 &size) const;
  bool AddChunk(const CKey &key, const Byte *p, size_t size, size_t &used);

  bool CheckNode(const CNodeRef &ref, const Byte *p) const;
  HRESULT ReadNode(const CNodeRef &ref, Byte *p);
  void GetChild(const CNodeRef &ref, const Byte *p, UInt32 index, CNodeRef &child) const;
  HRESULT Walk(const CNodeRef &ref, const CKey &from, const CKey &to, bool &damaged, const CItemFunc &func);
  // the last item at or before (key), and the key of the next one.
  // S_FALSE: the tree is damaged there
  struct CFound
  {
    bool Defined;
    CKey Key;
    const Byte *Data;   // until the next search
    UInt32 Size;
    CKey Next;          // kMaxKey: none
  };
  HRESULT Search(const CNodeRef &root, const CKey &key, CFound &found);
  HRESULT GetCsums(UInt64 addr, UInt32 numSectors, CByteBuffer &csums, std::vector<bool> &defined);
  void ReadData(UInt64 addr, Byte *data, UInt32 numSectors, HRESULT *states);

  static bool ParseInode(const Byte *p, UInt32 size, CInode &inode);
  HRESULT ReadRoots(const CNodeRef &rootTree);
  CSubvol *FindSubvol(UInt64 id);
  bool SetPrefix(CSubvol &subvol, unsigned depth);
  HRESULT ReadTree(const CSubvol &subvol, size_t maxEntries, CTreeFiles &files, IArchiveOpenCallback *callback);
  HRESULT AddItems(unsigned subvolIndex, CTreeFiles &files);
  HRESULT ReadLink(unsigned itemIndex);
  void ChooseSubvolumes(std::vector<unsigned> &order, std::vector<bool> &always) const;
  HRESULT AddPieces(const CInode &inode, CItem &item);
  HRESULT OpenVolume(const Byte *sb, IArchiveOpenCallback *callback);

  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
  void Close2() Z7_override
  {
    _chunks.clear();
    _subvols.clear();
    _inodes.clear();
    _hasCsums = false;
    _damaged = false;
    for (CCachedNode &n: _nodes)
    {
      n.Addr = 0;
      n.Data.Free();
    }
  }
  HRESULT LoadPieces(unsigned index) Z7_override;
  void GetPropList(const Byte *&props, UInt32 &num) const Z7_override;
  void GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop) Z7_override;
public:
  HRESULT DecodePiece(const CItem &item, const CPiece &piece, CByteBuffer &packed, Byte *dest) Z7_override;
};

// ---------- addresses ----------

const CChunk *CHandler::FindChunk(UInt64 addr) const
{
  size_t lo = 0, hi = _chunks.size();
  while (lo != hi)
  {
    const size_t mid = (lo + hi) / 2;
    if (_chunks[mid].Start <= addr)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo == 0)
    return NULL;
  const CChunk &c = _chunks[lo - 1];
  return addr - c.Start < c.Size ? &c : NULL;
}

// where copy number (copy) of (addr) is on this device, and how many bytes
// are together there. false: on another device
bool CHandler::Map(const CChunk &chunk, UInt64 addr, unsigned copy, UInt64 &pos, UInt64 &size) const
{
  const UInt64 offset = addr - chunk.Start;
  const unsigned num = (unsigned)chunk.Stripes.size();
  const UInt64 nr = offset / chunk.StripeSize;
  const UInt64 rem = offset % chunk.StripeSize;
  unsigned index = copy;
  UInt64 row = 0;
  bool striped = true;
  if (chunk.Type & kRaid_0)
  {
    index = (unsigned)(nr % num);
    row = nr / num;
  }
  else if (chunk.Type & kRaid_10)
  {
    const unsigned groups = num / chunk.SubStripes;
    index = (unsigned)(nr % groups) * chunk.SubStripes + copy;
    row = nr / groups;
  }
  else if (chunk.Type & (kRaid_5 | kRaid_6))
  {
    // the parity moves one device on with each row
    const unsigned numData = num - ((chunk.Type & kRaid_6) ? 2 : 1);
    row = nr / numData;
    index = (unsigned)((nr % numData + row) % num);
  }
  else
    striped = false;
  if (index >= num)
    return false;
  const CStripe &s = chunk.Stripes[index];
  if (s.Device != _device)
    return false;
  if (striped)
  {
    pos = s.Offset + row * chunk.StripeSize + rem;
    size = chunk.StripeSize - rem;
  }
  else
  {
    pos = s.Offset + offset;
    size = chunk.Size - offset;
  }
  return pos <= kMaxFileSize;
}

bool CHandler::AddChunk(const CKey &key, const Byte *p, size_t size, size_t &used)
{
  if (key.Type != kType_ChunkItem || size < 48)
    return false;
  CChunk c;
  c.Start = key.Offset;
  c.Size = GetUi64(p);
  c.StripeSize = GetUi64(p + 16);
  c.Type = GetUi64(p + 24);
  const unsigned num = GetUi16(p + 44);
  c.SubStripes = GetUi16(p + 46);
  used = 48 + (size_t)num * 32;
  if (num == 0 || used > size || c.Size == 0 || c.Start + c.Size < c.Start
      || c.StripeSize < _sectorSize || c.StripeSize > ((UInt32)1 << 30) || (c.StripeSize & (c.StripeSize - 1)) != 0)
    return false;
  if ((c.Type & kRaid_10) && (c.SubStripes == 0 || num % c.SubStripes != 0))
    return false;
  if (((c.Type & kRaid_5) && num < 2) || ((c.Type & kRaid_6) && num < 3))
    return false;
  for (unsigned i = 0; i < num; i++)
  {
    CStripe s;
    s.Device = GetUi64(p + 48 + i * 32);
    s.Offset = GetUi64(p + 48 + i * 32 + 8);
    if (s.Offset > kMaxFileSize)
      return false;
    c.Stripes.push_back(s);
  }
  _chunks.push_back(c);
  return true;
}

// ---------- trees ----------

static UInt32 NodeCount(const Byte *p) { return GetUi32(p + 96); }
static const Byte *LeafItem(const Byte *p, UInt32 i) { return p + kNodeHeaderSize + (size_t)i * kLeafItemSize; }
static const Byte *NodePtr(const Byte *p, UInt32 i) { return p + kNodeHeaderSize + (size_t)i * kNodePtrSize; }

// all that the rest of the code relies on: the counts, that the items' data
// are inside, and that keys go up. As a child's first key must also be the
// one its parent has, no walk sees a node twice.
bool CHandler::CheckNode(const CNodeRef &ref, const Byte *p) const
{
  if (!CheckCsum(_csumType, p + kCsumFieldSize, _nodeSize - kCsumFieldSize, p)
      || GetUi64(p + 48) != ref.Addr
      || GetUi64(p + 80) != ref.Gen
      || p[100] != ref.Level)
    return false;
  const UInt32 num = NodeCount(p);
  const UInt32 space = _nodeSize - kNodeHeaderSize;
  const unsigned itemSize = ref.Level == 0 ? kLeafItemSize : kNodePtrSize;
  if (num > space / itemSize)
    return false;
  if (num == 0)
    return ref.Level == 0 && !ref.HasKey;
  CKey prev;
  for (UInt32 i = 0; i < num; i++)
  {
    const Byte *e = p + kNodeHeaderSize + (size_t)i * itemSize;
    const CKey key(e);
    if (i == 0 ? (ref.HasKey && !(key == ref.Key)) : !(prev < key))
      return false;
    prev = key;
    if (ref.Level == 0)
    {
      const UInt32 offset = GetUi32(e + kKeySize);
      const UInt32 size = GetUi32(e + kKeySize + 4);
      if (offset < num * kLeafItemSize || offset > space || size > space - offset)
        return false;
    }
  }
  return true;
}

HRESULT CHandler::ReadNode(const CNodeRef &ref, Byte *p)
{
  if (ref.Level > kMaxLevel)
    return S_FALSE;
  const CChunk *chunk = FindChunk(ref.Addr);
  if (!chunk)
    return S_FALSE;
  const unsigned num = chunk->NumCopies();
  for (unsigned copy = 0; copy < num; copy++)
  {
    // a node can span stripes when they are on several devices
    bool ok = true;
    for (UInt32 done = 0; done < _nodeSize && ok;)
    {
      UInt64 pos, size;
      const UInt64 addr = ref.Addr + done;
      if (addr - chunk->Start >= chunk->Size || !Map(*chunk, addr, copy, pos, size))
      {
        ok = false;
        break;
      }
      const UInt32 n = (UInt32)MyMin(size, (UInt64)(_nodeSize - done));
      ok = ReadAt(_stream, pos, p + done, n) == S_OK;
      done += n;
    }
    if (ok && CheckNode(ref, p))
      return S_OK;
  }
  return S_FALSE;
}

void CHandler::GetChild(const CNodeRef &ref, const Byte *p, UInt32 index, CNodeRef &child) const
{
  const Byte *e = NodePtr(p, index);
  child.Key = CKey(e);
  child.HasKey = true;
  child.Addr = GetUi64(e + kKeySize);
  child.Gen = GetUi64(e + kKeySize + 8);
  child.Level = ref.Level - 1;
}

// calls (func) for the items from (from) to (to). Nodes that can't be read
// are skipped, and (damaged) set
HRESULT CHandler::Walk(const CNodeRef &ref, const CKey &from, const CKey &to, bool &damaged, const CItemFunc &func)
{
  CByteBuffer buf(_nodeSize);
  if (ReadNode(ref, buf) != S_OK)
  {
    damaged = true;
    return S_OK;
  }
  const Byte *p = buf;
  const UInt32 num = NodeCount(p);
  for (UInt32 i = 0; i < num; i++)
  {
    if (ref.Level == 0)
    {
      const Byte *e = LeafItem(p, i);
      const CKey key(e);
      if (key < from)
        continue;
      if (to < key)
        break;
      RINOK(func(key, p + kNodeHeaderSize + GetUi32(e + kKeySize), GetUi32(e + kKeySize + 4)))
      continue;
    }
    if (i + 1 < num && !(from < CKey(NodePtr(p, i + 1))))
      continue;
    CNodeRef child;
    GetChild(ref, p, i, child);
    if (to < child.Key)
      break;
    RINOK(Walk(child, from, to, damaged, func))
  }
  return S_OK;
}

HRESULT CHandler::Search(const CNodeRef &root, const CKey &key, CFound &found)
{
  found.Defined = false;
  found.Next = kMaxKey;
  CNodeRef ref = root;
  for (;;)
  {
    CCachedNode &n = _nodes[(size_t)(ref.Addr / _nodeSize) % kNumCachedNodes];
    if (n.Addr != ref.Addr || n.Data.Size() == 0 || !(GetUi64((const Byte *)n.Data + 80) == ref.Gen)
        || ((const Byte *)n.Data)[100] != ref.Level)
    {
      n.Addr = 0;
      if (n.Data.Size() != _nodeSize)
        n.Data.Alloc(_nodeSize);
      RINOK(ReadNode(ref, n.Data))
      n.Addr = ref.Addr;
    }
    const Byte *p = n.Data;
    const unsigned itemSize = ref.Level == 0 ? kLeafItemSize : kNodePtrSize;
    // the number of keys that aren't after (key)
    UInt32 lo = 0, hi = NodeCount(p);
    const UInt32 num = hi;
    while (lo != hi)
    {
      const UInt32 mid = (lo + hi) / 2;
      if (key < CKey(p + kNodeHeaderSize + (size_t)mid * itemSize))
        hi = mid;
      else
        lo = mid + 1;
    }
    if (lo < num)
      found.Next = CKey(p + kNodeHeaderSize + (size_t)lo * itemSize);
    if (lo == 0)
      return S_OK;      // all are after it
    if (ref.Level == 0)
    {
      const Byte *e = LeafItem(p, lo - 1);
      found.Defined = true;
      found.Key = CKey(e);
      found.Data = p + kNodeHeaderSize + GetUi32(e + kKeySize);
      found.Size = GetUi32(e + kKeySize + 4);
      return S_OK;
    }
    CNodeRef child;
    GetChild(ref, p, lo - 1, child);
    ref = child;
  }
}

// ---------- file data ----------

// the checksums of (numSectors) sectors from (addr); files that aren't
// copied on write (chattr +C) have none
HRESULT CHandler::GetCsums(UInt64 addr, UInt32 numSectors, CByteBuffer &csums, std::vector<bool> &defined)
{
  const unsigned csumSize = k_CsumSizes[_csumType];
  csums.Alloc((size_t)numSectors * csumSize);
  defined.assign(numSectors, false);
  if (!_hasCsums)
    return S_OK;
  for (UInt32 i = 0; i < numSectors;)
  {
    const UInt64 cur = addr + (UInt64)i * _sectorSize;
    CFound f;
    RINOK(Search(_csumRoot, CKey(kExtentCsumId, kType_ExtentCsum, cur), f))
    if (f.Defined && f.Key.Id == kExtentCsumId && f.Key.Type == kType_ExtentCsum)
    {
      const UInt64 index = (cur - f.Key.Offset) / _sectorSize;
      const UInt32 num = f.Size / csumSize;
      if (index < num)
      {
        const UInt32 n = MyMin(num - (UInt32)index, numSectors - i);
        memcpy((Byte *)csums + (size_t)i * csumSize, f.Data + (size_t)index * csumSize, (size_t)n * csumSize);
        std::fill(defined.begin() + i, defined.begin() + i + n, true);
        i += n;
        continue;
      }
    }
    if (f.Next.Id != kExtentCsumId || f.Next.Type != kType_ExtentCsum)
      break;
    const UInt64 skip = (f.Next.Offset - cur) / _sectorSize;
    if (skip >= numSectors - i)
      break;
    i += MyMax((UInt32)skip, (UInt32)1);
  }
  return S_OK;
}

// reads sectors that are together on the device, from the copy that is good
void CHandler::ReadData(UInt64 addr, Byte *data, UInt32 numSectors, HRESULT *states)
{
  for (UInt32 i = 0; i < numSectors; i++)
    states[i] = k_Hr_Unavailable;
  const CChunk *chunk = FindChunk(addr);
  CByteBuffer csums;
  std::vector<bool> defined;
  if (!chunk || GetCsums(addr, numSectors, csums, defined) != S_OK)
  {
    for (UInt32 i = 0; i < numSectors; i++)
      states[i] = k_Hr_DataError;
    return;
  }
  const unsigned csumSize = k_CsumSizes[_csumType];
  const unsigned numCopies = chunk->NumCopies();
  UInt32 numLeft = numSectors;
  bool first = true;
  for (unsigned copy = 0; copy < numCopies && numLeft != 0; copy++)
  {
    UInt64 pos, size;
    if (!Map(*chunk, addr, copy, pos, size))
      continue;
    // at first all at once; then only those that are still bad
    const bool whole = first && ReadAt(_stream, pos, data, (size_t)numSectors * _sectorSize) == S_OK;
    first = false;
    for (UInt32 i = 0; i < numSectors; i++)
    {
      if (states[i] == S_OK)
        continue;
      Byte *p = data + (size_t)i * _sectorSize;
      if (!whole && ReadAt(_stream, pos + (UInt64)i * _sectorSize, p, _sectorSize) != S_OK)
      {
        if (states[i] == k_Hr_Unavailable)
          states[i] = k_Hr_DataError;
        continue;
      }
      if (defined[i] && !CheckCsum(_csumType, p, _sectorSize, (const Byte *)csums + (size_t)i * csumSize))
      {
        states[i] = k_Hr_ChecksumError;
        continue;
      }
      states[i] = S_OK;
      numLeft--;
    }
  }
}

Z7_COM7F_IMF(CDataStream::Read(void *data, UInt32 size, UInt32 *processedSize))
{
  COM_TRY_BEGIN
  if (processedSize)
    *processedSize = 0;
  if (size == 0)
    return S_OK;
  const UInt32 sectorSize = _h->_sectorSize;
  CWindow *w = NULL;
  CWindow *oldest = _windows;
  for (CWindow &i: _windows)
  {
    if (i.LastUse != 0 && _pos >= i.Start && _pos - i.Start < (UInt64)i.States.size() * sectorSize)
    {
      w = &i;
      break;
    }
    if (i.LastUse < oldest->LastUse)
      oldest = &i;
  }
  if (!w)
  {
    const UInt32 kMinWindow = 1 << 16, kMaxWindow = 1 << 20;
    w = oldest;
    w->LastUse = 0;
    w->Start = _pos - _pos % sectorSize;
    const CChunk *chunk = _h->FindChunk(w->Start);
    if (!chunk)
      return k_Hr_DataError;
    UInt64 len = MyMin((UInt64)size, (UInt64)kMaxWindow) + (_pos - w->Start) + sectorSize - 1;
    len = MyMin(MyMax(len, (UInt64)kMinWindow), (UInt64)kMaxWindow);
    len = MyMin(len, chunk->Start + chunk->Size - w->Start);
    if (chunk->Type & (kRaid_0 | kRaid_10 | kRaid_5 | kRaid_6))
      len = MyMin(len, chunk->StripeSize - (w->Start - chunk->Start) % chunk->StripeSize);
    const UInt32 num = (UInt32)(len / sectorSize);
    if (num == 0)
      return k_Hr_DataError;
    if (w->Data.Size() < (size_t)num * sectorSize)
      w->Data.Alloc((size_t)num * sectorSize);
    w->States.assign(num, k_Hr_DataError);
    _h->ReadData(w->Start, w->Data, num, w->States.data());
  }
  w->LastUse = ++_useCount;
  const size_t offset = (size_t)(_pos - w->Start);
  size_t end = offset;
  for (size_t i = offset / sectorSize; i < w->States.size() && end < offset + size; i++)
  {
    if (w->States[i] != S_OK)
    {
      if (end == offset)
        return w->States[i];
      break;
    }
    end = (i + 1) * sectorSize;
  }
  size = (UInt32)MyMin((size_t)size, end - offset);
  memcpy(data, (const Byte *)w->Data + offset, size);
  _pos += size;
  if (processedSize)
    *processedSize = size;
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CDataStream::Seek(Int64 offset, UInt32 seekOrigin, UInt64 *newPosition))
{
  switch (seekOrigin)
  {
    case STREAM_SEEK_SET: break;
    case STREAM_SEEK_CUR: offset += (Int64)_pos; break;
    default: return STG_E_INVALIDFUNCTION;
  }
  if (offset < 0)
    return HRESULT_WIN32_ERROR_NEGATIVE_SEEK;
  _pos = (UInt64)offset;
  if (newPosition)
    *newPosition = _pos;
  return S_OK;
}

// ---------- compression ----------

// These unpack (destSize) bytes, which may be less than all; what is after
// the end of the packed data is zeros.

static HRESULT Unzlib(const Byte *src, size_t srcSize, Byte *dest, size_t destSize)
{
  z_stream z;
  memset(&z, 0, sizeof(z));
  if (inflateInit2(&z, 15) != Z_OK)
    return E_OUTOFMEMORY;
  z.next_in = (Bytef *)src;
  z.avail_in = (uInt)srcSize;
  z.next_out = dest;
  z.avail_out = (uInt)destSize;
  const int r = inflate(&z, Z_SYNC_FLUSH);
  const size_t rem = z.avail_out;
  inflateEnd(&z);
  if (r != Z_STREAM_END && !(rem == 0 && (r == Z_OK || r == Z_BUF_ERROR)))
    return k_Hr_DataError;
  memset(dest + destSize - rem, 0, rem);
  return S_OK;
}

static HRESULT Unzstd(const Byte *src, size_t srcSize, Byte *dest, size_t destSize)
{
  ZSTD_DStream *z = ZSTD_createDStream();
  if (!z)
    return E_OUTOFMEMORY;
  ZSTD_inBuffer in = { src, srcSize, 0 };
  ZSTD_outBuffer out = { dest, destSize, 0 };
  size_t r;
  for (;;)
  {
    const size_t inPos = in.pos, outPos = out.pos;
    r = ZSTD_decompressStream(z, &out, &in);
    if (ZSTD_isError(r) || r == 0 || out.pos == destSize || (in.pos == inPos && out.pos == outPos))
      break;
  }
  ZSTD_freeDStream(z);
  if (ZSTD_isError(r) || (r != 0 && out.pos != destSize))
    return k_Hr_DataError;
  memset(dest + out.pos, 0, destSize - out.pos);
  return S_OK;
}

// the total size, then segments, each of up to a sector of data after its
// size, which is never split between two sectors
static HRESULT Unlzo(const Byte *src, size_t srcSize, Byte *dest, size_t destSize, UInt32 sectorSize)
{
  if (srcSize < 4)
    return k_Hr_DataError;
  const UInt32 total = GetUi32(src);
  if (total < 4 || total > srcSize)
    return k_Hr_DataError;
  CByteBuffer tail;     // a sector's data when less than that is wanted
  size_t pos = 4, done = 0;
  while (done < destSize && pos < total)
  {
    const size_t left = sectorSize - pos % sectorSize;
    if (left < 4)
      pos += left;
    if (pos > total || total - pos < 4)
      return k_Hr_DataError;
    const UInt32 size = GetUi32(src + pos);
    pos += 4;
    if (size > total - pos)
      return k_Hr_DataError;
    Byte *to = dest + done;
    if (destSize - done < sectorSize)
    {
      tail.Alloc(sectorSize);
      to = tail;
    }
    SizeT outLen = sectorSize;
    SizeT inLen = size;
    if (NSquashfs::LzoDecode(to, &outLen, src + pos, &inLen) != S_OK)
      return k_Hr_DataError;
    pos += size;
    if (to != dest + done)
    {
      outLen = MyMin((size_t)outLen, destSize - done);
      memcpy(dest + done, to, outLen);
    }
    done += outLen;
    if (outLen != sectorSize)
      break;
  }
  memset(dest + done, 0, destSize - done);
  return S_OK;
}

static HRESULT Unpack(unsigned method, const Byte *src, size_t srcSize, Byte *dest, size_t destSize, UInt32 sectorSize)
{
  switch (method)
  {
    case kCompr_Zlib: return Unzlib(src, srcSize, dest, destSize);
    case kCompr_Lzo: return Unlzo(src, srcSize, dest, destSize, sectorSize);
    case kCompr_Zstd: return Unzstd(src, srcSize, dest, destSize);
    default: return k_Hr_Unsupported;
  }
}

// CPiece::Aux: the method, and above it where the piece is in the unpacked data
HRESULT CHandler::DecodePiece(const CItem &, const CPiece &piece, CByteBuffer &packed, Byte *dest)
{
  const unsigned method = (unsigned)piece.Aux & 0xFF;
  const size_t offset = (size_t)(piece.Aux >> 8);
  const size_t size = (size_t)piece.Size;
  if (offset == 0)
    return Unpack(method, packed, packed.Size(), dest, size, _sectorSize);
  CByteBuffer buf(offset + size);
  RINOK(Unpack(method, packed, packed.Size(), buf, buf.Size(), _sectorSize))
  memcpy(dest, (const Byte *)buf + offset, size);
  return S_OK;
}

// ---------- files ----------

HRESULT CHandler::AddPieces(const CInode &inode, CItem &item)
{
  item.Pieces.Clear();
  item.Inline.Free();
  item.Size = item.PackSize = 0;
  bool damaged = false;
  UInt64 pos = 0;
  RINOK(Walk(_subvols[inode.Subvol].Root,
      CKey(inode.Id, kType_ExtentData, 0), CKey(inode.Id, kType_ExtentData, ~(UInt64)0), damaged,
      [&](const CKey &key, const Byte *p, UInt32 size) -> HRESULT
  {
    if (key.Offset >= inode.Size)
      return S_OK;      // allocated past the end
    if (size < kExtentHeaderSize || key.Offset < pos)
      return k_Hr_DataError;
    if (key.Offset != pos)
      item.AddPiece(0, 0, key.Offset - pos, kMethod_Zero);
    pos = key.Offset;
    const UInt64 rem = inode.Size - pos;
    const UInt64 unpackSize = GetUi64(p + 8);
    const unsigned method = p[16];
    if (p[17] != 0 || GetUi16(p + 18) != 0 || method >= kCompr_NumMax)
      return k_Hr_Unsupported;
    if (p[20] == kExtent_Inline)
    {
      // there is one at most, at the start
      if (pos != 0 || unpackSize > _nodeSize)
        return k_Hr_DataError;
      const UInt32 packSize = size - kExtentHeaderSize;
      const size_t n = (size_t)MyMin(unpackSize, rem);
      if (n == 0)
        return S_OK;
      item.Inline.Alloc(n);
      if (method == kCompr_None)
      {
        if (packSize < n)
          return k_Hr_DataError;
        memcpy(item.Inline, p + kExtentHeaderSize, n);
      }
      else
        RINOK(Unpack(method, p + kExtentHeaderSize, packSize, item.Inline, n, _sectorSize))
      item.AddPiece(0, n, n, kMethod_Inline);
      pos = n;
      return S_OK;
    }
    if (size < kExtentSize || p[20] > kExtent_Prealloc)
      return k_Hr_DataError;
    const UInt64 addr = GetUi64(p + 21);
    const UInt64 packSize = GetUi64(p + 29);
    const UInt64 offset = GetUi64(p + 37);
    const UInt64 extentSize = GetUi64(p + 45);
    if (extentSize == 0 || extentSize > kMaxFileSize || offset > kMaxFileSize)
      return k_Hr_DataError;
    const UInt64 n = MyMin(extentSize, rem);
    if (addr == 0 || p[20] == kExtent_Prealloc)
      item.AddPiece(0, 0, n, kMethod_Zero);
    else if (addr > kMaxFileSize)
      return k_Hr_DataError;
    else if (method != kCompr_None)
    {
      if (unpackSize > kMaxCompressed || packSize > kMaxCompressed || packSize == 0
          || offset > unpackSize || extentSize > unpackSize - offset)
        return k_Hr_DataError;
      item.AddPiece(addr, packSize, n, kMethod_Custom, method | (offset << 8), kStream_Data);
    }
    else
    {
      const UInt64 start = addr + offset;
      bool joined = false;
      if (!item.Pieces.IsEmpty())
      {
        CPiece &last = item.Pieces.Back();
        if (last.Method == kMethod_Stored && last.Offset + last.Size == start)
        {
          last.Size += n;
          last.PackSize += n;
          joined = true;
        }
      }
      if (!joined)
        item.AddPiece(start, n, n, kMethod_Stored, 0, kStream_Data);
    }
    pos += n;
    return S_OK;
  }))
  if (damaged)
    return k_Hr_DataError;
  if (pos < inode.Size)
    item.AddPiece(0, 0, inode.Size - pos, kMethod_Zero);
  item.Size = inode.Size;
  return S_OK;
}

HRESULT CHandler::LoadPieces(unsigned index)
{
  CItem &item = _items[index];
  if (item.Size == 0 || !item.Pieces.IsEmpty())
    return S_OK;
  const UInt64 size = item.Size;
  const UInt64 packSize = item.PackSize;
  const HRESULT res = AddPieces(_inodes[(size_t)item.Aux], item);
  item.Size = size;
  item.PackSize = packSize;
  if (res != S_OK)
    item.Pieces.Clear();
  return res;
}

bool CHandler::ParseInode(const Byte *p, UInt32 size, CInode &inode)
{
  if (size < 160)
    return false;
  inode.Size = GetUi64(p + 16);
  inode.NumLinks = GetUi32(p + 40);
  inode.Uid = GetUi32(p + 44);
  inode.Gid = GetUi32(p + 48);
  inode.Mode = GetUi32(p + 52);
  inode.ATime.Parse(p + 112);
  inode.CTime_.Parse(p + 124);
  inode.MTime.Parse(p + 136);
  inode.OTime.Parse(p + 148);
  inode.PackSize = 0;
  inode.Methods = 0;
  inode.Seen = false;
  return inode.Size <= kMaxFileSize;
}

// the trees of files, and the checksums'
HRESULT CHandler::ReadRoots(const CNodeRef &rootTree)
{
  struct CRef
  {
    UInt64 Parent, Child, Dir;
    AString Name;
  };
  std::vector<CRef> refs;
  RINOK(Walk(rootTree, CKey(), kMaxKey, _damaged,
      [&](const CKey &key, const Byte *p, UInt32 size) -> HRESULT
  {
    if (key.Type == kType_RootItem)
    {
      if (key.Id != kTree_Fs && key.Id != kTree_Csum && (key.Id < kFirstFreeId || key.Id > kLastFreeId))
        return S_OK;
      if (size < 239)
      {
        _damaged = true;
        return S_OK;
      }
      CSubvol s;
      s.Id = key.Id;
      s.Root.Gen = GetUi64(p + 160);
      s.RootDir = GetUi64(p + 168);
      s.Root.Addr = GetUi64(p + 176);
      s.BytesUsed = GetUi64(p + 192);
      s.Flags = GetUi64(p + 208);
      s.Root.Level = p[238];
      s.Parent = s.ParentDir = 0;
      s.PrefixState = CSubvol::kPrefix_No;
      memset(s.Uuid, 0, sizeof(s.Uuid));
      memset(s.ParentUuid, 0, sizeof(s.ParentUuid));
      // the second half is valid if an old kernel didn't write since
      if (size >= 279 && GetUi64(p + 239) == s.Root.Gen)
      {
        memcpy(s.Uuid, p + 247, 16);
        memcpy(s.ParentUuid, p + 263, 16);
      }
      if (key.Id == kTree_Csum)
      {
        _csumRoot = s.Root;
        _hasCsums = true;
        return S_OK;
      }
      if (GetUi32(p + 216) == 0)
        return S_OK;        // being deleted
      if (!_subvols.empty() && _subvols.back().Id == s.Id)
        _subvols.back() = s;
      else
        _subvols.push_back(s);
    }
    else if (key.Type == kType_RootRef)
    {
      if (size < 18 || GetUi16(p + 16) > size - 18)
      {
        _damaged = true;
        return S_OK;
      }
      CRef r;
      r.Parent = key.Id;
      r.Child = key.Offset;
      r.Dir = GetUi64(p);
      r.Name.SetFrom_CalcLen((const char *)(p + 18), GetUi16(p + 16));
      refs.push_back(r);
    }
    return S_OK;
  }))
  for (const CRef &r: refs)
    if (CSubvol *s = FindSubvol(r.Child))
      if (s->Id != kTree_Fs)
      {
        s->Parent = r.Parent;
        s->ParentDir = r.Dir;
        s->Name = r.Name;
      }
  return S_OK;
}

CSubvol *CHandler::FindSubvol(UInt64 id)
{
  size_t lo = 0, hi = _subvols.size();
  while (lo != hi)
  {
    const size_t mid = (lo + hi) / 2;
    if (_subvols[mid].Id < id)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < _subvols.size() && _subvols[lo].Id == id ? &_subvols[lo] : NULL;
}

// the path of a subvolume, found from the inside out: its parent may not be
// listed. false: it isn't in any folder
bool CHandler::SetPrefix(CSubvol &subvol, unsigned depth)
{
  if (subvol.PrefixState != CSubvol::kPrefix_No)
    return subvol.PrefixState == CSubvol::kPrefix_Yes;
  if (subvol.Id == kTree_Fs)
  {
    subvol.PrefixState = CSubvol::kPrefix_Yes;
    return true;
  }
  subvol.PrefixState = CSubvol::kPrefix_Busy;     // a loop ends here
  CSubvol *parent = subvol.Parent == 0 ? NULL : FindSubvol(subvol.Parent);
  bool ok = parent && depth < kMaxDepth && SetPrefix(*parent, depth + 1);
  if (ok)
  {
    UString path = NameField((const Byte *)subvol.Name.Ptr(), subvol.Name.Len(), false);
    UInt64 dir = subvol.ParentDir;
    for (unsigned i = 0; ok && dir != parent->RootDir; i++)
    {
      CFound f;
      ok = i < kMaxDepth
          && Search(parent->Root, CKey(dir, kType_InodeRef, ~(UInt64)0), f) == S_OK
          && f.Defined && f.Key.Id == dir && f.Key.Type == kType_InodeRef
          && f.Size >= 10 && GetUi16(f.Data + 8) <= f.Size - 10;
      if (ok)
      {
        path.InsertAtFront(L'/');
        path.Insert(0, NameField(f.Data + 10, GetUi16(f.Data + 8), false));
        dir = f.Key.Offset;
        ok = path.Len() <= kMaxPathLen;
      }
    }
    if (ok)
    {
      subvol.Prefix = parent->Prefix;
      subvol.Prefix += path;
      subvol.Prefix += L'/';
      ok = subvol.Prefix.Len() <= kMaxPathLen;
    }
  }
  subvol.PrefixState = ok ? CSubvol::kPrefix_Yes : CSubvol::kPrefix_Bad;
  return ok;
}

// E_FAIL: more than (maxEntries)
HRESULT CHandler::ReadTree(const CSubvol &subvol, size_t maxEntries, CTreeFiles &files, IArchiveOpenCallback *callback)
{
  bool tooMany = false;
  size_t numReported = 0;
  const HRESULT res = Walk(subvol.Root, CKey(), kMaxKey, _damaged,
      [&](const CKey &key, const Byte *p, UInt32 size) -> HRESULT
  {
    if (key.Type == kType_InodeItem)
    {
      if (key.Id < kFirstFreeId || key.Id > kLastFreeId)
        return S_OK;
      CInode inode;
      if (!ParseInode(p, size, inode))
      {
        _damaged = true;
        return S_OK;
      }
      inode.Id = key.Id;
      files.Inodes.push_back(inode);
    }
    else if (key.Type == kType_DirIndex)
    {
      const UInt32 len = size < 30 ? 0 : GetUi16(p + 27);
      if (len == 0 || len > size - 30)
      {
        _damaged = true;
        return S_OK;
      }
      if (files.Entries.size() >= maxEntries)
      {
        tooMany = true;
        return E_FAIL;
      }
      const CKey child(p);
      CDirEntry e;
      e.Dir = key.Id;
      e.Child = child.Id;
      e.IsSubvol = child.Type == kType_RootItem;
      e.Name = files.Names.size();
      e.NameLen = len;
      files.Names.append((const char *)(p + 30), len);
      files.Entries.push_back(e);
      if (callback && files.Entries.size() - numReported >= 10000)
      {
        numReported = files.Entries.size();
        const UInt64 num = _items.Size() + numReported;
        RINOK(callback->SetCompleted(&num, NULL))
      }
    }
    else if (key.Type == kType_ExtentData)
    {
      // only for the list; AddPieces checks more
      if (files.Inodes.empty() || files.Inodes.back().Id != key.Id || size < kExtentHeaderSize)
        return S_OK;
      CInode &inode = files.Inodes.back();
      const unsigned method = p[16];
      if (p[20] == kExtent_Inline)
      {
        inode.PackSize += size - kExtentHeaderSize;
        if (inode.IsLink() && method == kCompr_None && key.Offset == 0 && inode.Size == size - kExtentHeaderSize)
        {
          CLinkTarget t;
          t.Id = key.Id;
          t.Pos = files.Names.size();
          t.Len = size - kExtentHeaderSize;
          files.Names.append((const char *)(p + kExtentHeaderSize), t.Len);
          files.Links.push_back(t);
        }
      }
      else if (size >= kExtentSize && GetUi64(p + 21) != 0)
      {
        const UInt64 packSize = GetUi64(p + 29);
        const UInt64 extentSize = GetUi64(p + 45);
        const UInt64 unpackSize = GetUi64(p + 8);
        // a part of a compressed extent counts for its share
        inode.PackSize += method == kCompr_None || unpackSize == 0 || extentSize >= unpackSize
            || packSize > kMaxCompressed || unpackSize > kMaxCompressed ?
            MyMin(method == kCompr_None ? extentSize : packSize, kMaxFileSize) :
            packSize * extentSize / unpackSize;
      }
      else
        return S_OK;
      if (method < kCompr_NumMax)
        inode.Methods |= (Byte)(1 << method);
    }
    return S_OK;
  });
  return tooMany ? E_FAIL : res;
}

HRESULT CHandler::ReadLink(unsigned itemIndex)
{
  CItem &item = _items[itemIndex];
  if (item.Size == 0 || item.Size > (1 << 16))
    return S_FALSE;
  CItem own;
  RINOK(AddPieces(_inodes[(size_t)item.Aux], own))
  CMyComPtr<IInStream> s;
  RINOK(CreateOwnStream(&own, s))
  CByteBuffer buf((size_t)item.Size);
  if (ReadAt(s, 0, buf, buf.Size()) != S_OK)
    return S_FALSE;
  item.SymLink = NameField(buf, buf.Size(), true);
  return S_OK;
}

// makes the items of a subvolume: its folders, starting from its root
HRESULT CHandler::AddItems(unsigned subvolIndex, CTreeFiles &files)
{
  const UInt64 subvolId = _subvols[subvolIndex].Id;
  const size_t firstInode = _inodes.size();
  for (CInode &i: files.Inodes)
    i.Subvol = subvolIndex;
  _inodes.insert(_inodes.end(), files.Inodes.begin(), files.Inodes.end());
  std::vector<CInode>().swap(files.Inodes);

  const auto findInode = [&](UInt64 id) -> size_t
  {
    size_t lo = firstInode, hi = _inodes.size();
    while (lo != hi)
    {
      const size_t mid = (lo + hi) / 2;
      if (_inodes[mid].Id < id)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo < _inodes.size() && _inodes[lo].Id == id ? lo : (size_t)0 - 1;
  };
  // the inodes of subvolumes inside this one go after these
  std::vector<CInode> others;
  const size_t numInodes = _inodes.size();

  struct CDir
  {
    UInt64 Id;
    int Item;       // -1: the root
  };
  std::vector<CDir> dirs;
  {
    CDir d;
    d.Id = _subvols[subvolIndex].RootDir;
    d.Item = -1;
    dirs.push_back(d);
    const size_t root = findInode(d.Id);
    if (root == (size_t)0 - 1)
      _damaged = true;
    else
      _inodes[root].Seen = true;
  }
  for (size_t i = 0; i < dirs.size(); i++)
  {
    const CDir dir = dirs[i];
    UString prefix;
    if (dir.Item < 0)
      prefix = _subvols[subvolIndex].Prefix;
    else
    {
      prefix = _items[(unsigned)dir.Item].Path;
      prefix += L'/';
    }
    size_t e = (size_t)(std::lower_bound(files.Entries.begin(), files.Entries.end(), dir.Id,
        [](const CDirEntry &a, UInt64 id) { return a.Dir < id; }) - files.Entries.begin());
    for (; e < files.Entries.size() && files.Entries[e].Dir == dir.Id; e++)
    {
      const CDirEntry &entry = files.Entries[e];
      const Byte *name = (const Byte *)files.Names.data() + entry.Name;
      CItem item;
      item.Path = prefix;
      item.Path += NameField(name, entry.NameLen, false);
      if (item.Path.Len() > kMaxPathLen)
      {
        _damaged = true;
        continue;
      }
      if (entry.IsSubvol)
      {
        CInode inode;
        memset(&inode, 0, sizeof(inode));
        inode.Id = kFirstFreeId;
        inode.Mode = S_IFDIR_ | 0555;
        inode.NumLinks = 1;
        // in a snapshot, the subvolumes that were inside are empty folders
        const CSubvol *s = FindSubvol(entry.Child);
        const bool here = s && s->Parent == subvolId && s->ParentDir == dir.Id
            && s->Name.Len() == entry.NameLen && memcmp(s->Name.Ptr(), name, entry.NameLen) == 0;
        CFound f;
        if (here)
        {
          const CKey key(s->RootDir, kType_InodeItem, 0);
          if (Search(s->Root, key, f) == S_OK && f.Defined && f.Key == key && ParseInode(f.Data, f.Size, inode))
            item.MTime_Defined = true;
          else
            _damaged = true;
          inode.Id = s->RootDir;
          inode.Subvol = (UInt32)(s - _subvols.data());
        }
        else
          inode.Subvol = subvolIndex;
        item.IsDir = true;
        item.PosixAttrib = inode.Mode;
        item.Aux = numInodes + others.size();
        others.push_back(inode);
        if (item.MTime_Defined)
          inode.MTime.ToFileTime(item.MTime);
        _items.Add(item);
        continue;
      }
      const size_t n = findInode(entry.Child);
      if (n == (size_t)0 - 1)
      {
        _damaged = true;
        continue;
      }
      CInode &inode = _inodes[n];
      item.IsDir = inode.IsDir();
      item.PosixAttrib = inode.Mode;
      item.MTime_Defined = true;
      inode.MTime.ToFileTime(item.MTime);
      item.Aux = n;
      if (inode.HasData())
      {
        item.Size = inode.Size;
        item.PackSize = inode.PackSize;
      }
      if (item.IsDir)
      {
        if (inode.Seen)
        {
          _damaged = true;
          continue;
        }
        inode.Seen = true;
        CDir d;
        d.Id = inode.Id;
        d.Item = (int)_items.Size();
        dirs.push_back(d);
      }
      const unsigned index = _items.Add(item);
      if (inode.IsLink())
      {
        const auto t = std::lower_bound(files.Links.begin(), files.Links.end(), inode.Id,
            [](const CLinkTarget &a, UInt64 id) { return a.Id < id; });
        if (t != files.Links.end() && t->Id == inode.Id)
          _items[index].SymLink = NameField((const Byte *)files.Names.data() + t->Pos, t->Len, true);
        else if (ReadLink(index) != S_OK)
          _damaged = true;
      }
    }
  }
  _inodes.insert(_inodes.end(), others.begin(), others.end());
  return S_OK;
}

// The order in which subvolumes are listed, and those that always are. Of
// snapshots and what they were made from, that is the one that changed last:
// usually the one in use, which may be a snapshot itself after a rollback.
// The others follow, the last changed first, while there is room.
void CHandler::ChooseSubvolumes(std::vector<unsigned> &order, std::vector<bool> &always) const
{
  const unsigned num = (unsigned)_subvols.size();
  // the families: subvolumes joined by the ids they and their originals have
  // (an original may be deleted, and still joins its snapshots)
  struct CId
  {
    Byte Uuid[16];
    unsigned Subvol;
  };
  std::vector<CId> ids;
  std::vector<unsigned> family(num);
  for (unsigned i = 0; i < num; i++)
  {
    family[i] = i;
    CId id;
    id.Subvol = i;
    if (_subvols[i].HasUuid())
    {
      memcpy(id.Uuid, _subvols[i].Uuid, 16);
      ids.push_back(id);
    }
    if (_subvols[i].IsSnapshot())
    {
      memcpy(id.Uuid, _subvols[i].ParentUuid, 16);
      ids.push_back(id);
    }
  }
  const auto find = [&](unsigned i)
  {
    while (family[i] != i)
    {
      family[i] = family[family[i]];
      i = family[i];
    }
    return i;
  };
  std::sort(ids.begin(), ids.end(), [](const CId &a, const CId &b) { return memcmp(a.Uuid, b.Uuid, 16) < 0; });
  for (size_t i = 1; i < ids.size(); i++)
    if (memcmp(ids[i - 1].Uuid, ids[i].Uuid, 16) == 0)
      family[find(ids[i].Subvol)] = find(ids[i - 1].Subvol);

  order.clear();
  for (unsigned i = 0; i < num; i++)
    order.push_back(i);
  std::sort(order.begin(), order.end(), [&](unsigned a, unsigned b)
  {
    const CSubvol &x = _subvols[a], &y = _subvols[b];
    if (x.Root.Gen != y.Root.Gen)
      return x.Root.Gen > y.Root.Gen;
    // both unchanged since the snapshot was made
    const bool rx = (x.Flags & kRootFlag_ReadOnly) != 0, ry = (y.Flags & kRootFlag_ReadOnly) != 0;
    if (rx != ry)
      return ry;
    return a < b;
  });
  always.assign(num, false);
  std::vector<bool> done(num, false);
  std::vector<unsigned> first, rest;
  for (unsigned i: order)
  {
    const unsigned f = find(i);
    if (_subvols[i].Id == kTree_Fs || !done[f])
    {
      always[i] = true;
      first.push_back(i);
      if (_subvols[i].Id != kTree_Fs)
        done[f] = true;
    }
    else
      rest.push_back(i);
  }
  order = first;
  order.insert(order.end(), rest.begin(), rest.end());
}

// ---------- the volume ----------

static bool CheckSuper(const Byte *sb)
{
  if (memcmp(sb + kMagicOffset, k_Signature, sizeof(k_Signature)) != 0)
    return false;
  const UInt32 sectorSize = GetUi32(sb + 0x90);
  const UInt32 nodeSize = GetUi32(sb + 0x94);
  return sectorSize >= (1 << 9) && sectorSize <= (1 << 16) && (sectorSize & (sectorSize - 1)) == 0
      && nodeSize >= (1 << 12) && nodeSize <= (1 << 16) && (nodeSize & (nodeSize - 1)) == 0
      && GetUi16(sb + 0xC4) < Z7_ARRAY_SIZE(k_CsumSizes)
      && GetUi32(sb + 0xA0) <= 0x800;
}

static bool CheckSuperCsum(const Byte *sb)
{
  return CheckCsum(GetUi16(sb + 0xC4), sb + kCsumFieldSize, kSuperSize - kCsumFieldSize, sb);
}

HRESULT CHandler::OpenVolume(const Byte *sb, IArchiveOpenCallback *callback)
{
  _sectorSize = GetUi32(sb + 0x90);
  _nodeSize = GetUi32(sb + 0x94);
  _csumType = GetUi16(sb + 0xC4);
  _device = GetUi64(sb + 0xC9);

  // the chunks that hold the chunk tree
  for (size_t pos = 0, size = GetUi32(sb + 0xA0); pos < size;)
  {
    size_t used = 0;
    if (size - pos < kKeySize || !AddChunk(CKey(sb + 0x32B + pos), sb + 0x32B + pos + kKeySize, size - pos - kKeySize, used))
    {
      _damaged = true;
      break;
    }
    pos += kKeySize + used;
  }
  std::sort(_chunks.begin(), _chunks.end());
  const std::vector<CChunk> systemChunks = _chunks;

  CNodeRef chunkRoot;
  chunkRoot.Addr = GetUi64(sb + 0x58);
  chunkRoot.Gen = GetUi64(sb + 0xA4);
  chunkRoot.Level = sb[0xC7];
  std::vector<CChunk> chunks;
  RINOK(Walk(chunkRoot, CKey(), kMaxKey, _damaged,
      [&](const CKey &key, const Byte *p, UInt32 size) -> HRESULT
  {
    if (key.Type != kType_ChunkItem)
      return S_OK;
    // AddChunk adds to _chunks, which the walk uses
    size_t used;
    const size_t num = _chunks.size();
    if (!AddChunk(key, p, size, used))
    {
      _damaged = true;
      return S_OK;
    }
    chunks.push_back(_chunks.back());
    _chunks.resize(num);
    return S_OK;
  }))
  if (!chunks.empty())
    _chunks = chunks;     // the tree's order is by address
  else
    _damaged = true;

  CNodeRef rootTree;
  rootTree.Addr = GetUi64(sb + 0x50);
  rootTree.Gen = GetUi64(sb + 0x48);
  rootTree.Level = sb[0xC6];
  RINOK(ReadRoots(rootTree))

  _extraStreams.AddNew() = new CDataStream(this);

  std::vector<unsigned> order;
  std::vector<bool> always;
  ChooseSubvolumes(order, always);
  size_t maxItems = kMaxItems;
  if (const char *s = getenv("Z7QT_BTRFS_MAX_ITEMS"))     // for the tests
    maxItems = strtoul(s, NULL, 10);
  unsigned numSkipped = 0;
  UInt64 tooBig = ~(UInt64)0;       // a tree of this size didn't fit
  for (unsigned i: order)
  {
    if (!SetPrefix(_subvols[i], 0))
      continue;
    const CSubvol &s = _subvols[i];
    size_t room = ~(size_t)0;
    if (!always[i])
    {
      room = _items.Size() < maxItems ? maxItems - _items.Size() : 0;
      if (room == 0 || s.BytesUsed >= tooBig)
      {
        numSkipped++;
        continue;
      }
    }
    CTreeFiles files;
    const HRESULT res = ReadTree(s, room, files, callback);
    if (res == E_FAIL && !always[i])
    {
      tooBig = s.BytesUsed;
      numSkipped++;
      continue;
    }
    RINOK(res)
    RINOK(AddItems(i, files))
  }
  if (numSkipped != 0)
  {
    _warning.Add_UInt32(numSkipped);
    _warning += numSkipped == 1 ? " older snapshot isn't listed" : " older snapshots aren't listed";
    _warning += ", as there are too many files. Their folders are empty";
  }
  if (GetUi64(sb + 0x60) != 0)
  {
    if (!_warning.IsEmpty())
      _warning.Add_LF();
    _warning += "The volume is in use or wasn't unmounted. The last changes may be missing";
  }
  if (!_hasCsums)
    _damaged = true;
  return S_OK;
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *callback)
{
  Close2();
  RINOK(GetStreamSize(stream, _fileSize))
  Byte sb[kSuperSize];
  if (_fileSize < kSuperOffset + kSuperSize)
    return S_FALSE;
  RINOK(ReadAt(stream, kSuperOffset, sb, kSuperSize))
  if (memcmp(sb + kMagicOffset, k_Signature, sizeof(k_Signature)) != 0)
    return S_FALSE;
  if (!CheckSuper(sb) || !CheckSuperCsum(sb))
  {
    // the newest good copy
    _damaged = true;
    bool found = false;
    for (const UInt64 pos: kSuperCopies)
    {
      Byte sb2[kSuperSize];
      if (_fileSize >= pos + kSuperSize && ReadAt(stream, pos, sb2, kSuperSize) == S_OK
          && CheckSuper(sb2) && CheckSuperCsum(sb2)
          && (!found || GetUi64(sb2 + 0x48) > GetUi64(sb + 0x48)))
      {
        memcpy(sb, sb2, kSuperSize);
        found = true;
      }
    }
    if (!found)
      return S_FALSE;
  }
  _stream = stream;       // for the reads below
  _comment = NameField(sb + 0x12B, 256, true);
  _phySize = GetUi64(sb + 0xC9 + 8);
  if (_phySize > _fileSize)
  {
    _errorFlags |= kpv_ErrorFlags_UnexpectedEnd;
    _phySize = _fileSize;
  }

  const UInt64 unknown = GetUi64(sb + 0xBC) & ~(UInt64)(UInt32)kIncompat_Known;
  if (unknown != 0)
  {
    char s[32];
    ConvertUInt64ToHex(unknown, s);
    _error = "The volume uses Btrfs features that are not supported: 0x";
    _error += s;
    return S_OK;
  }
  RINOK(OpenVolume(sb, callback))
  if (_damaged)
    _errorFlags |= kpv_ErrorFlags_HeadersError;
  return S_OK;
}

// ---------- properties ----------

static const Byte kProps[] =
{
  kpidPath,
  kpidIsDir,
  kpidSize,
  kpidPackSize,
  kpidMTime,
  kpidCTime,
  kpidATime,
  kpidPosixAttrib,
  kpidMethod,
  kpidINode,
  kpidLinks,
  kpidSymLink,
  kpidUserId,
  kpidGroupId
};

void CHandler::GetPropList(const Byte *&props, UInt32 &num) const
{
  props = kProps;
  num = Z7_ARRAY_SIZE(kProps);
}

static const char * const k_Methods[kCompr_NumMax] = { "Copy", "Deflate", "LZO", "ZSTD" };

static void TimeToProp(const CTime &t, NCOM::CPropVariant &prop)
{
  if (t.Sec == 0 && t.Ns == 0)
    return;
  FILETIME ft;
  t.ToFileTime(ft);
  prop = ft;
}

void CHandler::GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop)
{
  const CInode &inode = _inodes[(size_t)item.Aux];
  switch (propID)
  {
    case kpidCTime: TimeToProp(inode.OTime, prop); break;
    case kpidATime: TimeToProp(inode.ATime, prop); break;
    case kpidChangeTime: TimeToProp(inode.CTime_, prop); break;
    case kpidINode: prop = inode.Id; break;
    // inode numbers are a subvolume's own: with this, the same number in
    // two of them isn't a hard link
    case kpidStreamId: prop = _subvols[inode.Subvol].Id; break;
    case kpidLinks: prop = inode.NumLinks; break;
    case kpidUserId: prop = inode.Uid; break;
    case kpidGroupId: prop = inode.Gid; break;
    case kpidMethod:
      if (!item.IsDir && inode.Methods != 0)
      {
        AString s;
        for (unsigned i = 0; i < kCompr_NumMax; i++)
          // stored parts are usual in compressed files
          if ((inode.Methods >> i) & 1 && (i != kCompr_None || inode.Methods == 1))
            s.Add_OptSpaced(k_Methods[i]);
        prop = s;
      }
      break;
    default: break;
  }
}

API_FUNC_static_IsArc IsArc_Btrfs(const Byte *p, size_t size)
{
  if (size < kSuperOffset + kSuperSize)
    return k_IsArc_Res_NEED_MORE;
  return memcmp(p + kSuperOffset + kMagicOffset, k_Signature, sizeof(k_Signature)) == 0 ?
      k_IsArc_Res_YES : k_IsArc_Res_NO;
}
}

// (the signature's offset doesn't fit in the field for it)
REGISTER_ARC_I_NO_SIG(
  "Btrfs", "btrfs img", NULL, 0x9D,
  0,
  NArcInfoFlags::kPureStartOpen,
  IsArc_Btrfs)

}}
