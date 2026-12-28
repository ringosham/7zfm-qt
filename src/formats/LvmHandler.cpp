// LvmHandler.cpp -- 7zfm-qt: LVM2 physical volumes (Linux logical volumes),
// read only, from a partition, a device or an image of one. Each logical
// volume is an image to open.
//
// The text parser is from upstream's LvmHandler.cpp, which upstream doesn't
// build: it only takes a group named VolGroup00, volumes in one piece, and
// the first disk's place for data on any disk. The rest is new.
//
// Volumes made of "striped" segments (one stripe: linear) are read, if all
// of it is on this disk; else they are "unavailable data". Other kinds
// (thin, RAID, cache, snapshots...) are listed, as an unsupported method.

#include "C/7zCrc.h"

#include "Common/ComTry.h"
#include "Common/MyBuffer.h"
#include "Common/StringToInt.h"

#include "Windows/PropVariantUtils.h"
#include "Windows/TimeUtils.h"

#include "7zip/Common/RegisterArc.h"
#include "7zip/Common/StreamUtils.h"

#include "common/ItemArchive.h"

#include <string.h>
#include <set>
#include <string>

using namespace NWindows;

namespace NArchive {
namespace NLvm {

using namespace NItemArc;

static const unsigned kSectorSize = 512;
static const Byte k_Signature[] = { 'L', 'A', 'B', 'E', 'L', 'O', 'N', 'E' };
static const Byte k_Type[] = { 'L', 'V', 'M', '2', ' ', '0', '0', '1' };
static const Byte k_MetaMagic[] = { ' ', 'L', 'V', 'M', '2', ' ', 'x', '[', '5', 'A', '%', 'r', '0', 'N', '*', '>' };

static const unsigned kIdSize = 32;
static const UInt32 kMaxTextSize = (UInt32)1 << 24;
static const UInt64 kMaxVolumeSize = (UInt64)1 << 62;

static const UInt32 kRawLocn_Ignored = 1 << 0;
static const UInt32 kPvExt_Used = 1 << 0;

static UInt32 LvmCrc(const Byte *p, size_t size) { return CrcUpdate(0xF597A6CF, p, size); }

// ---------- the text: name = value, name = [values], name { ... } ----------

struct CPropVal
{
  bool IsNumber;
  AString String;
  UInt64 Number;

  CPropVal(): IsNumber(false), Number(0) {}
};

struct CConfigProp
{
  AString Name;
  bool IsVector;
  CPropVal Val;
  CObjectVector<CPropVal> Vector;

  CConfigProp(): IsVector(false) {}
};

class CConfigItem
{
public:
  AString Name;
  CObjectVector<CConfigProp> Props;
  CObjectVector<CConfigItem> Items;

  const char *ParseItem(const char *s, int numAllowedLevels);

  const CConfigProp *FindProp(const char *name) const;
  bool GetNumber(const char *name, UInt64 &val) const;
  bool GetString(const char *name, AString &val) const;
  const CConfigItem *FindSubItem(const char *name) const;
};

static bool IsSpaceChar(char c)
{
  return (c == ' ' || c == '\t' || c == 0x0D || c == 0x0A);
}

static const char *SkipSpaces(const char *s)
{
  for (;; s++)
  {
    if (*s == '#')
      while (*s != 0 && *s != '\n')
        s++;
    if (!IsSpaceChar(*s))
      return s;
  }
}

const CConfigProp *CConfigItem::FindProp(const char *name) const
{
  FOR_VECTOR (i, Props)
    if (Props[i].Name == name)
      return &Props[i];
  return NULL;
}

bool CConfigItem::GetNumber(const char *name, UInt64 &val) const
{
  val = 0;
  const CConfigProp *prop = FindProp(name);
  if (!prop || prop->IsVector || !prop->Val.IsNumber)
    return false;
  val = prop->Val.Number;
  return true;
}

bool CConfigItem::GetString(const char *name, AString &val) const
{
  val.Empty();
  const CConfigProp *prop = FindProp(name);
  if (!prop || prop->IsVector || prop->Val.IsNumber)
    return false;
  val = prop->Val.String;
  return true;
}

const CConfigItem *CConfigItem::FindSubItem(const char *name) const
{
  FOR_VECTOR (i, Items)
    if (Items[i].Name == name)
      return &Items[i];
  return NULL;
}

static const char *ParseValue(const char *s, CPropVal &val)
{
  s = SkipSpaces(s);
  if (*s == '\"')
  {
    s++;
    val.IsNumber = false;
    for (;;)
    {
      char c = *s++;
      if (c == '\"')
        break;
      if (c == '\\')
        c = *s++;
      if (c == 0)
        return NULL;
      val.String += c;
    }
  }
  else
  {
    const char *end;
    val.IsNumber = true;
    val.Number = ConvertStringToUInt64(s, &end);
    if (s == end)
      return NULL;
    s = end;
  }
  return SkipSpaces(s);
}

// up to the end, or the '}' that ends the item. NULL: an error
const char *CConfigItem::ParseItem(const char *s, int numAllowedLevels)
{
  if (numAllowedLevels < 0)
    return NULL;
  for (;;)
  {
    s = SkipSpaces(s);
    const char *beg = s;
    while (*s != 0 && *s != '}' && *s != '=' && *s != '{' && !IsSpaceChar(*s))
      s++;
    if (s == beg)
      return (*s == 0 || *s == '}') ? s : NULL;
    AString name;
    name.SetFrom(beg, (unsigned)(s - beg));
    s = SkipSpaces(s);

    if (*s == '{')
    {
      CConfigItem &item = Items.AddNew();
      item.Name = name;
      s = item.ParseItem(s + 1, numAllowedLevels - 1);
      if (!s || *s != '}')
        return NULL;
      s++;
      continue;
    }
    if (*s != '=')
      return NULL;

    s = SkipSpaces(s + 1);
    CConfigProp &prop = Props.AddNew();
    prop.Name = name;
    if (*s != '[')
    {
      s = ParseValue(s, prop.Val);
      if (!s)
        return NULL;
      continue;
    }
    prop.IsVector = true;
    s = SkipSpaces(s + 1);
    while (*s != ']')
    {
      s = ParseValue(s, prop.Vector.AddNew());
      if (!s)
        return NULL;
      if (*s == ',')
        s = SkipSpaces(s + 1);
      else if (*s != ']')
        return NULL;
    }
    s++;
  }
}

// ---------- a striped segment ----------

class CStripedStream Z7_final:
  public IInStream,
  public CMyUnknownImp
{
  Z7_IFACES_IMP_UNK_2(ISequentialInStream, IInStream)
  UInt64 _pos;
public:
  CMyComPtr<IInStream> Stream;
  CRecordVector<UInt64> Starts;   // of the stripes in Stream
  UInt64 StripeSize;
  UInt64 Size;

  CStripedStream(): _pos(0), StripeSize(0), Size(0) {}
};

Z7_COM7F_IMF(CStripedStream::Read(void *data, UInt32 size, UInt32 *processedSize))
{
  if (processedSize)
    *processedSize = 0;
  if (size == 0 || _pos >= Size)
    return S_OK;
  const UInt64 chunk = _pos / StripeSize;
  const UInt64 inChunk = _pos % StripeSize;
  const UInt64 rem = MyMin(StripeSize - inChunk, Size - _pos);
  if (size > rem)
    size = (UInt32)rem;
  const unsigned n = Starts.Size();
  RINOK(InStream_SeekSet(Stream, Starts[(unsigned)(chunk % n)] + chunk / n * StripeSize + inChunk))
  UInt32 got = 0;
  const HRESULT res = Stream->Read(data, size, &got);
  _pos += got;
  if (processedSize)
    *processedSize = got;
  return res;
}

Z7_COM7F_IMF(CStripedStream::Seek(Int64 offset, UInt32 seekOrigin, UInt64 *newPosition))
{
  switch (seekOrigin)
  {
    case STREAM_SEEK_SET: break;
    case STREAM_SEEK_CUR: offset += (Int64)_pos; break;
    case STREAM_SEEK_END: offset += (Int64)Size; break;
    default: return STG_E_INVALIDFUNCTION;
  }
  if (offset < 0)
    return HRESULT_WIN32_ERROR_NEGATIVE_SEEK;
  _pos = (UInt64)offset;
  if (newPosition)
    *newPosition = _pos;
  return S_OK;
}

// ---------- handler ----------

struct CDisk
{
  AString Name;     // "pv0"
  bool IsThis;
  UInt64 Start;     // of its first extent, in bytes
};

class CHandler Z7_final: public CHandlerBase
{
  UInt64 _extentSize;               // in bytes
  CObjectVector<CDisk> _disks;
  CRecordVector<HRESULT> _states;   // of the items: S_OK, or why they can't be read

  HRESULT Open2(IInStream *stream, IArchiveOpenCallback *callback) Z7_override;
  void Close2() Z7_override;
  HRESULT LoadPieces(unsigned index) Z7_override { return _states[index]; }
  void GetPropList(const Byte *&props, UInt32 &num) const Z7_override;
  void GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop) Z7_override;

  HRESULT AddSegment(IInStream *stream, const CConfigItem &seg, UInt64 numExtents, CItem &item);
  bool AddVolume(IInStream *stream, const CConfigItem &lv, const char *snapshotKind);
  bool ReadGroup(IInStream *stream, const CConfigItem &group, const char *diskId);
};

void CHandler::Close2()
{
  _extentSize = 0;
  _disks.Clear();
  _states.Clear();
}

static bool HasFlag(const CConfigItem &item, const char *name, const char *flag)
{
  const CConfigProp *prop = item.FindProp(name);
  if (prop)
    FOR_VECTOR (i, prop->Vector)
      if (prop->Vector[i].String == flag)
        return true;
  return false;
}

// S_OK, or why the segment can't be read
HRESULT CHandler::AddSegment(IInStream *stream, const CConfigItem &seg, UInt64 numExtents, CItem &item)
{
  AString type;
  UInt64 numStripes;
  if (!seg.GetString("type", type) || (type != "striped" && type != "linear"))
    return k_Hr_Unsupported;
  const CConfigProp *stripes = seg.FindProp("stripes");
  if (!seg.GetNumber("stripe_count", numStripes) || numStripes == 0
      || !stripes || !stripes->IsVector || stripes->Vector.Size() % 2 != 0
      || stripes->Vector.Size() / 2 != numStripes
      || numExtents % numStripes != 0)
    return k_Hr_DataError;

  const UInt64 stripeExtents = numExtents / numStripes;
  CRecordVector<UInt64> starts;
  for (unsigned i = 0; i < stripes->Vector.Size(); i += 2)
  {
    const CPropVal &name = stripes->Vector[i];
    const CPropVal &extent = stripes->Vector[i + 1];
    if (name.IsNumber || !extent.IsNumber)
      return k_Hr_DataError;
    const CDisk *disk = NULL;
    FOR_VECTOR (k, _disks)
      if (_disks[k].Name == name.String)
        disk = &_disks[k];
    // not a disk: another volume (as when pvmove was interrupted)
    if (!disk)
      return k_Hr_Unsupported;
    if (!disk->IsThis)
      return k_Hr_Unavailable;
    const UInt64 maxExtents = kMaxVolumeSize / _extentSize;
    if (extent.Number > maxExtents || stripeExtents > maxExtents - extent.Number)
      return k_Hr_DataError;
    starts.Add(disk->Start + extent.Number * _extentSize);
  }

  const UInt64 size = numExtents * _extentSize;
  if (numStripes == 1)
  {
    item.AddPiece(starts[0], size, size, kMethod_Stored);
    return S_OK;
  }
  UInt64 stripeSize;    // in sectors
  if (!seg.GetNumber("stripe_size", stripeSize) || stripeSize == 0
      || stripeSize > _extentSize / kSectorSize || _extentSize / kSectorSize % stripeSize != 0)
    return k_Hr_DataError;
  CStripedStream *spec = new CStripedStream;
  CMyComPtr<IInStream> striped = spec;
  spec->Stream = stream;
  spec->Starts = starts;
  spec->StripeSize = stripeSize * kSectorSize;
  spec->Size = size;
  _extraStreams.Add(striped);
  item.AddPiece(0, size, size, kMethod_Stored, 0, _extraStreams.Size());
  return S_OK;
}

// (snapshotKind): what it's shown as if it's part of a snapshot, or NULL
bool CHandler::AddVolume(IInStream *stream, const CConfigItem &lv, const char *snapshotKind)
{
  CItem &item = _items.AddNew();
  const unsigned stateIndex = _states.Add(S_OK);
  item.Path = NameField((const Byte *)lv.Name.Ptr(), lv.Name.Len(), false);
  item.Path += L".img";
  lv.GetNumber("creation_time", item.Aux);

  HRESULT state = snapshotKind ? k_Hr_Unsupported : S_OK;
  UInt64 numExtents = 0;
  const UInt64 maxExtents = kMaxVolumeSize / _extentSize;
  UInt64 count;
  if (!lv.GetNumber("segment_count", count))
    return false;
  for (UInt64 i = 1; i <= count; i++)
  {
    AString name ("segment");
    name.Add_UInt64(i);
    // they are in order, if nothing is wrong
    const CConfigItem *seg = i <= lv.Items.Size() ? &lv.Items[(unsigned)(i - 1)] : NULL;
    UInt64 start, num;
    if (!seg || seg->Name != name
        || !seg->GetNumber("start_extent", start)
        || !seg->GetNumber("extent_count", num)
        || start != numExtents
        || num > maxExtents - numExtents)
      return false;
    numExtents += num;
    if (item.Method.IsEmpty())
    {
      UInt64 numStripes;
      seg->GetString("type", item.Method);
      if (item.Method == "striped" && seg->GetNumber("stripe_count", numStripes) && numStripes == 1)
        item.Method = "linear";
    }
    if (state == S_OK)
      state = AddSegment(stream, *seg, num, item);
    if (state == k_Hr_DataError)
      return false;
  }
  if (snapshotKind)
    item.Method = snapshotKind;
  item.Size = numExtents * _extentSize;
  if (state != S_OK)
  {
    item.Pieces.Clear();
    item.PackSize = 0;
  }
  _states[stateIndex] = state;
  return true;
}

// false: something in it is wrong
bool CHandler::ReadGroup(IInStream *stream, const CConfigItem &group, const char *diskId)
{
  UInt64 extentSectors;
  if (!group.GetNumber("extent_size", extentSectors) || extentSectors == 0 || extentSectors > ((UInt64)1 << 40))
    return false;
  _extentSize = extentSectors * kSectorSize;

  const CConfigItem *disks = group.FindSubItem("physical_volumes");
  if (!disks)
    return false;
  FOR_VECTOR (i, disks->Items)
  {
    const CConfigItem &d = disks->Items[i];
    CDisk &disk = _disks.AddNew();
    disk.Name = d.Name;
    AString id;
    UInt64 start;
    if (!d.GetString("id", id) || !d.GetNumber("pe_start", start) || start > kMaxVolumeSize / kSectorSize)
      return false;
    id.RemoveChar('-');
    disk.IsThis = (id == diskId);
    disk.Start = start * kSectorSize;
  }

  const CConfigItem *volumes = group.FindSubItem("logical_volumes");
  if (!volumes)
    return true;    // a new group has none
  // a snapshot is one more volume that joins two others: the origin and the
  // store, which has the blocks that changed and isn't an image by itself.
  // While one is merged back, the origin isn't whole either
  std::set<std::string> stores, merging;
  FOR_VECTOR (i, volumes->Items)
    FOR_VECTOR (k, volumes->Items[i].Items)
    {
      const CConfigItem &seg = volumes->Items[i].Items[k];
      AString type, name;
      if (!seg.GetString("type", type) || type != "snapshot")
        continue;
      if (seg.GetString("cow_store", name))
        stores.insert(name.Ptr());
      else if (seg.GetString("merging_store", name))
      {
        stores.insert(name.Ptr());
        if (seg.GetString("origin", name))
          merging.insert(name.Ptr());
      }
    }

  bool ok = true;
  FOR_VECTOR (i, volumes->Items)
  {
    const CConfigItem &lv = volumes->Items[i];
    const bool isStore = stores.count(lv.Name.Ptr()) != 0;
    AString type;
    if (!lv.Items.IsEmpty())
      lv.Items[0].GetString("type", type);
    // hidden ones are parts of others
    if (type == "snapshot" || (!isStore && !HasFlag(lv, "status", "VISIBLE")))
      continue;
    const char *kind = NULL;
    if (isStore)
      kind = "snapshot";
    else if (merging.count(lv.Name.Ptr()) != 0)
      kind = "snapshot-merge";
    if (!AddVolume(stream, lv, kind))
    {
      _states.Back() = k_Hr_DataError;
      _items.Back().Pieces.Clear();
      ok = false;
    }
  }
  return ok;
}

// the text of the metadata area at (offset). S_FALSE: damaged. No text if
// it's empty, or marked as not in use
static HRESULT ReadText(IInStream *stream, UInt64 offset, UInt64 size, AString &text)
{
  text.Empty();
  Byte h[kSectorSize];
  RINOK(ReadAt(stream, offset, h, kSectorSize))
  if (GetUi32(h) != LvmCrc(h + 4, kSectorSize - 4)
      || memcmp(h + 4, k_MetaMagic, sizeof(k_MetaMagic)) != 0
      || GetUi32(h + 0x14) != 1
      || GetUi64(h + 0x18) != offset
      || GetUi64(h + 0x20) != size)
    return S_FALSE;
  // the text in use; the next place is for one that isn't yet
  const Byte *p = h + 0x28;
  const UInt64 textOffset = GetUi64(p);
  const UInt64 textSize = GetUi64(p + 8);
  if (textOffset == 0 || textSize == 0 || (GetUi32(p + 0x14) & kRawLocn_Ignored) != 0)
    return S_OK;
  if (textSize > kMaxTextSize || textOffset < kSectorSize || textOffset >= size || textSize > size - kSectorSize)
    return S_FALSE;
  CByteBuffer buf((size_t)textSize);
  // the area is used in circles, after its header
  const size_t first = (size_t)MyMin(textSize, size - textOffset);
  RINOK(ReadAt(stream, offset + textOffset, buf, first))
  if (first != textSize)
    RINOK(ReadAt(stream, offset + kSectorSize, buf + first, (size_t)textSize - first))
  if (GetUi32(p + 0x10) != LvmCrc(buf, buf.Size()))
    return S_FALSE;
  text.SetFrom_CalcLen((const char *)(const Byte *)buf, (unsigned)textSize);
  return S_OK;
}

static bool IsLabel(const Byte *p)
{
  return memcmp(p, k_Signature, sizeof(k_Signature)) == 0
      && GetUi64(p + 8) == 1    // the sector it is in
      && memcmp(p + 24, k_Type, sizeof(k_Type)) == 0;
}

HRESULT CHandler::Open2(IInStream *stream, IArchiveOpenCallback *)
{
  Byte label[kSectorSize];
  RINOK(ReadAt(stream, kSectorSize, label, kSectorSize))
  if (!IsLabel(label) || GetUi32(label + 16) != LvmCrc(label + 20, kSectorSize - 20))
    return S_FALSE;
  unsigned pos = GetUi32(label + 20);
  if (pos < 32 || pos > kSectorSize - kIdSize - 8)
    return S_FALSE;
  AString diskId;
  diskId.SetFrom_CalcLen((const char *)label + pos, kIdSize);
  pos += kIdSize;
  {
    // the partition can be larger than the volume on it
    UInt64 size;
    RINOK(GetStreamSize(stream, size))
    _phySize = MyMax(size, GetUi64(label + pos));
    pos += 8;
  }

  // two lists of places, each ended by an empty one: the extents, and the
  // copies of the metadata
  CRecordVector<UInt64> areas;    // offset, size
  for (unsigned list = 0; list < 2; list++)
    for (;;)
    {
      if (pos > kSectorSize - 16)
        return S_FALSE;
      const UInt64 offset = GetUi64(label + pos);
      const UInt64 size = GetUi64(label + pos + 8);
      pos += 16;
      if (offset == 0)
        break;
      if (list == 1)
      {
        areas.Add(offset);
        areas.Add(size);
      }
    }
  const bool inGroup = pos <= kSectorSize - 8 && GetUi32(label + pos) >= 2
      && (GetUi32(label + pos + 4) & kPvExt_Used) != 0;

  // the newest copy that isn't damaged
  CConfigItem root;
  const CConfigItem *group = NULL;
  UInt64 seqno = 0;
  bool damaged = false;
  for (unsigned i = 0; i < areas.Size(); i += 2)
  {
    AString text;
    const HRESULT res = ReadText(stream, areas[i], areas[i + 1], text);
    if (res != S_OK && res != S_FALSE)
      return res;
    if (res == S_OK && text.IsEmpty())
      continue;
    CConfigItem cfg;
    const char *end = NULL;
    if (res == S_OK)
      end = cfg.ParseItem(text, 10);
    if (!end || *end != 0 || cfg.Items.IsEmpty())
    {
      damaged = true;
      continue;
    }
    UInt64 n;
    cfg.Items[0].GetNumber("seqno", n);
    if (group && n <= seqno)
      continue;
    root = cfg;
    group = &root.Items[0];
    seqno = n;
  }

  if (!group)
  {
    if (damaged)
      _errorFlags = kpv_ErrorFlags_HeadersError;
    else if (inGroup)
      _error = "The list of volumes is on another disk of the volume group";
    else
      _error = "The disk is not in a volume group";
    return S_OK;
  }
  _comment = "Volume group ";
  _comment += NameField((const Byte *)group->Name.Ptr(), group->Name.Len(), true);
  if (!ReadGroup(stream, *group, diskId))
    _errorFlags = kpv_ErrorFlags_HeadersError;
  return S_OK;
}

static const Byte kProps[] =
{
  kpidPath,
  kpidSize,
  kpidPackSize,
  kpidCTime,
  kpidMethod
};

void CHandler::GetPropList(const Byte *&props, UInt32 &num) const
{
  props = kProps;
  num = Z7_ARRAY_SIZE(kProps);
}

void CHandler::GetMoreProp(const CItem &item, PROPID propID, NCOM::CPropVariant &prop)
{
  if (propID == kpidCTime && item.Aux != 0)
  {
    FILETIME ft;
    if (NTime::UnixTime64_To_FileTime((Int64)item.Aux, ft))
      prop = ft;
  }
}

API_FUNC_static_IsArc IsArc_Lvm(const Byte *p, size_t size)
{
  if (size < kSectorSize + 32)
    return k_IsArc_Res_NEED_MORE;
  return IsLabel(p + kSectorSize) ? k_IsArc_Res_YES : k_IsArc_Res_NO;
}
}

REGISTER_ARC_I(
  "LVM", "lvm img", NULL, 0xBF,
  k_Signature,
  kSectorSize,
  0,
  IsArc_Lvm)

}}
