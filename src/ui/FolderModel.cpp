// FolderModel.cpp

#include "FolderModel.h"

#include "Common/IntToString.h"
#include "Windows/FileName.h"
#include "Windows/PropVariant.h"
#include "Windows/PropVariantConv.h"

#include "7zip/PropID.h"
#include "7zip/UI/Common/PropIDUtils.h"
#include "7zip/UI/FileManager/PropertyName.h"

#include "IconProvider.h"
#include "ListFormat.h"
#include "QtConv.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

#include <sys/stat.h>

using namespace NWindows;

static int g_FolderAccessBlocked = 0;
void FolderAccess_Block() { g_FolderAccessBlocked++; }
void FolderAccess_Unblock() { g_FolderAccessBlocked--; }
bool FolderAccess_IsBlocked() { return g_FolderAccessBlocked > 0; }

FolderModel::FolderModel(QObject *parent): QAbstractTableModel(parent), _timestampLevel(kTimestampPrintLevel_MIN) {}

void FolderModel::Clear()
{
  beginResetModel();
  _cache.clear();
  _folder.Release();
  _sort.SetFolder(NULL);
  _columns.clear();
  _rows.clear();
  _dots = false;
  endResetModel();
}

void FolderModel::UpdateCells()
{
  _cache.clear();
  if (!_rows.isEmpty() && !_columns.isEmpty())
    emit dataChanged(index(0, 0), index(_rows.size() - 1, _columns.size() - 1));
}

void FolderModel::LoadColumns()
{
  _columns.clear();
  UInt32 numProps = 0;
  _folder->GetNumberOfProperties(&numProps);
  for (UInt32 i = 0; i < numProps; i++)
  {
    CMyComBSTR name;
    PROPID propID;
    VARTYPE varType;
    if (_folder->GetPropertyInfo(i, &name, &propID, &varType) != S_OK)
      continue;
    // upstream CPanel::InitColumns() never shows kpidIsDir; kpidPrefix
    // (the Path column) only exists in flat mode
    if (propID == kpidIsDir)
      continue;
    CColumn c;
    c.ID = propID;
    c.Name = ToQ(GetNameOfProperty(propID, name));
    c.IsRaw = false;
    _columns.append(c);
  }
  CMyComPtr<IArchiveGetRawProps> rawProps;
  _folder.QueryInterface(IID_IArchiveGetRawProps, &rawProps);
  if (rawProps)
  {
    UInt32 numRaw = 0;
    rawProps->GetNumRawProps(&numRaw);
    for (UInt32 i = 0; i < numRaw; i++)
    {
      CMyComBSTR name;
      PROPID propID;
      if (rawProps->GetRawPropInfo(i, &name, &propID) != S_OK)
        continue;
      if (propID == kpidNtSecure || propID == kpidNtReparse)
        continue;
      CColumn c;
      c.ID = propID;
      c.Name = ToQ(GetNameOfProperty(propID, name));
      c.IsRaw = true;
      _columns.append(c);
    }
  }
  // Name always first
  for (int i = 0; i < _columns.size(); i++)
    if (_columns[i].ID == kpidName && i != 0)
    {
      _columns.move(i, 0);
      break;
    }
}

void FolderModel::SetFolder(IFolderFolder *folder, bool showDots)
{
  beginResetModel();
  _cache.clear();
  _folder = folder;
  _dots = showDots;
  const PROPID oldSort = _sort.SortID;
  const bool oldAsc = _sort.Ascending;
  _sort.SetFolder(folder);
  _isDevicesFolder = false;
  _fsPrefix.Empty();
  {
    bool isFsFolder = false;
    NCOM::CPropVariant prop;
    if (folder->GetFolderProperty(kpidType, &prop) == S_OK && prop.vt == VT_BSTR)
    {
      const UString type(prop.bstrVal);
      _isDevicesFolder = type == L"FSDrives";
      isFsFolder = type == L"FSFolder";
    }
    prop.Clear();
    if (isFsFolder && folder->GetFolderProperty(kpidPath, &prop) == S_OK && prop.vt == VT_BSTR)
    {
      _fsPrefix = prop.bstrVal;
      NWindows::NFile::NName::NormalizeDirPathPrefix(_fsPrefix);
    }
  }
  LoadColumns();
  if (CanSortBy(oldSort))
  {
    _sort.SortID = oldSort;
    _sort.Ascending = oldAsc;
  }
  else
  {
    _sort.SortID = kpidName;
    _sort.Ascending = true;
  }
  _sort.IsRawSortProp = 0;
  FillRows();
  endResetModel();
}

void FolderModel::Reload()
{
  if (!_folder)
    return;
  beginResetModel();
  _cache.clear();
  FillRows();
  endResetModel();
}

HRESULT FolderModel::Refresh()
{
  emit layoutAboutToBeChanged();
  _cache.clear();
  const QModelIndexList old = persistentIndexList();
  std::vector<std::wstring> paths;
  for (const QModelIndex &i : old)
    paths.push_back(ItemRelPath(i.row()).Ptr());
  const HRESULT res = _folder->LoadItems();
  FillRows();
  std::unordered_map<std::wstring, int> rows;
  if (!old.isEmpty())
    for (int row = 0; row < _rows.size(); row++)
      rows.emplace(ItemRelPath(row).Ptr(), row);
  QModelIndexList now;
  for (int k = 0; k < old.size(); k++)
  {
    const auto row = rows.find(paths[(size_t)k]);
    now.append(row == rows.end() ? QModelIndex() : index(row->second, old[k].column()));
  }
  changePersistentIndexList(old, now);
  emit layoutChanged();
  return res;
}

void FolderModel::FillRows()
{
  _rows.clear();
  UInt32 n = 0;
  _folder->GetNumberOfItems(&n);
  _rows.reserve((int)n + 1);
  if (_dots)
    _rows.append(kParentIndex);
  for (UInt32 i = 0; i < n; i++)
    _rows.append(i);
  Sort();
}

// the ".." row stays first
void FolderModel::Sort()
{
  _sort.IsRawSortProp = 0;
  for (const CColumn &c : _columns)
    if (c.ID == _sort.SortID)
      _sort.IsRawSortProp = c.IsRaw ? 1 : 0;
  const CSortContext &ctx = _sort;
  std::stable_sort(_rows.begin() + (_dots ? 1 : 0), _rows.end(), [&ctx](UInt32 a, UInt32 b) {
    return ctx.Compare(a, b) < 0;
  });
}

void FolderModel::SetRealIcons(bool on)
{
  if (_realIcons == on)
    return;
  _realIcons = on;
  UpdateCells();
}

int FolderModel::ColumnOfPropID(PROPID id) const
{
  for (int i = 0; i < _columns.size(); i++)
    if (_columns[i].ID == id)
      return i;
  return -1;
}

int FolderModel::SortColumn() const { return ColumnOfPropID(_sort.SortID); }

void FolderModel::SortByPropID(PROPID propID, bool ascending)
{
  emit layoutAboutToBeChanged();
  _cache.clear();
  const QModelIndexList old = persistentIndexList();
  QVector<UInt32> oldReal;
  for (const QModelIndex &i : old)
    oldReal.append(_rows[i.row()]);
  _sort.SortID = propID;
  _sort.Ascending = ascending;
  Sort();
  QModelIndexList now;
  for (int k = 0; k < old.size(); k++)
    now.append(index(RowOfRealIndex(oldReal[k]), old[k].column()));
  changePersistentIndexList(old, now);
  emit layoutChanged();
}

bool FolderModel::CanSortBy(PROPID propID) const
{
  return propID == kpidExtension || propID == kpidNoProperty || ColumnOfPropID(propID) >= 0;
}

void FolderModel::SortByColumn(int column)
{
  if (column >= 0 && column < _columns.size())
    SortBy(_columns[column].ID);
}

void FolderModel::SortBy(PROPID id)
{
  if (!_folder || !CanSortBy(id))
    return;
  if (id == _sort.SortID)
    SortByPropID(id, !_sort.Ascending);
  else
    SortByPropID(id, CSortContext::DefaultAscending(id));
}

int FolderModel::RowOfRealIndex(UInt32 realIndex) const
{
  for (int i = 0; i < _rows.size(); i++)
    if (_rows[i] == realIndex)
      return i;
  return -1;
}

UString FolderModel::ItemRelPath(int row) const
{
  if (IsParentRow(row))
    return ItemName(row);
  UString s;
  NCOM::CPropVariant prop;
  if (_folder->GetProperty(_rows[row], kpidPrefix, &prop) == S_OK && prop.vt == VT_BSTR)
    s = prop.bstrVal;
  s += ItemName(row);
  return s;
}

int FolderModel::RowOfRelPath(const UString &relPath) const
{
  for (int i = 0; i < _rows.size(); i++)
    if (ItemRelPath(i) == relPath)
      return i;
  return -1;
}

UString FolderModel::ItemModifiedTime(int row) const
{
  if (!_folder || row < 0 || row >= _rows.size() || _rows[row] == kParentIndex)
    return UString();
  return GetItemText(_folder, _sort.FolderGetItemName, _rows[row], kpidMTime, _timestampLevel);
}

UInt64 FolderModel::ItemSize(int row) const
{
  if (IsParentRow(row))
    return 0;
  NCOM::CPropVariant prop;
  if (_folder->GetProperty(_rows[row], kpidSize, &prop) != S_OK)
    return 0;
  UInt64 v = 0;
  ConvertPropVariantToUInt64(prop, v);
  return v;
}

int FolderModel::rowCount(const QModelIndex &parent) const
{
  return parent.isValid() ? 0 : _rows.size();
}

int FolderModel::columnCount(const QModelIndex &parent) const
{
  return parent.isValid() ? 0 : _columns.size();
}

Qt::ItemFlags FolderModel::flags(const QModelIndex &index) const
{
  if (!index.isValid())
    return Qt::NoItemFlags;
  if (IsParentRow(index.row()))
    return Qt::ItemIsEnabled | Qt::ItemNeverHasChildren;
  Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemNeverHasChildren | Qt::ItemIsDragEnabled;
  if (_editable && index.column() == 0)
    f |= Qt::ItemIsEditable;
  return f;
}

bool FolderModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
  if (role != Qt::EditRole || !index.isValid() || index.column() != 0 || IsParentRow(index.row()))
    return false;
  const QString name = value.toString();
  if (name.isEmpty() || name == ToQ(_sort.GetItemName(_rows[index.row()])))
    return false;
  emit RenameRequested(_rows[index.row()], name);
  return false;  // the panel reloads the folder after the rename
}

QVariant FolderModel::data(const QModelIndex &index, int role) const
{
  if (!index.isValid() || !_folder)
    return QVariant();
  const quint64 key = ((quint64)(quint32)index.row() << 24) | ((quint64)(index.column() & 0xFFFF) << 8) | (quint64)(role & 0xFF);
  if (FolderAccess_IsBlocked())
    return _cache.value(key);
  QVariant v = DataImpl(index, role);
  if (role == Qt::DisplayRole || role == Qt::DecorationRole || role == kIsFolderRole)
  {
    if (_cache.size() > 20000)
      _cache.clear();
    _cache.insert(key, v);
  }
  return v;
}

QVariant FolderModel::DataImpl(const QModelIndex &index, int role) const
{
  const UInt32 real = _rows[index.row()];
  const CColumn &col = _columns[index.column()];
  if (real == kParentIndex)
  {
    switch (role)
    {
      case Qt::DisplayRole:
        return col.ID == kpidName ? QVariant(QStringLiteral("..")) : QVariant();
      case Qt::DecorationRole:
        return index.column() == 0 ? QVariant(GetIconProvider().Folder()) : QVariant();
      case Qt::TextAlignmentRole:
        return QVariant(Qt::AlignLeft | Qt::AlignVCenter);
      case kIsFolderRole:
        return true;
      case kRealIndexRole:
        return (uint)real;
    }
    return QVariant();
  }
  switch (role)
  {
    case Qt::EditRole:
      if (col.ID == kpidName)
        return ToQ(_sort.GetItemName(real));
      return QVariant();
    case Qt::DisplayRole:
    case Qt::ToolTipRole:
    {
      if (col.IsRaw)
      {
        const void *data;
        UInt32 size, type;
        if (_sort.FolderRawProps && _sort.FolderRawProps->GetRawProp(real, col.ID, &data, &size, &type) == S_OK
            && size != 0 && size <= 64)
        {
          char temp[64 * 2 + 2];
          ConvertDataToHex_Upper(temp, (const Byte *)data, size);
          return QString::fromLatin1(temp);
        }
        return QVariant();
      }
      if (role == Qt::ToolTipRole && col.ID != kpidName)
        return QVariant();
      return ToQ(GetItemText(_folder, _sort.FolderGetItemName, real, col.ID, _timestampLevel));
    }
    case Qt::DecorationRole:
    {
      if (index.column() != 0)
        return QVariant();
      const bool isFolder = _sort.IsItem_Folder(real);
      if (!isFolder && _isDevicesFolder)
        return GetIconProvider().ForDevice();
      const QString name = ToQ(_sort.GetItemName(real));
      const QIcon icon = _realIcons && !_fsPrefix.IsEmpty()
          ? GetIconProvider().ForPath(_fsPrefix + ItemRelPath(index.row()), name, isFolder)
          : isFolder ? GetIconProvider().Folder() : GetIconProvider().ForFile(name);
      return IsItemLink(real) ? GetIconProvider().WithLinkEmblem(icon) : icon;
    }
    case Qt::TextAlignmentRole:
      if (IsSizeProp(col.ID) || col.ID == kpidCRC)
        return QVariant(Qt::AlignRight | Qt::AlignVCenter);
      return QVariant(Qt::AlignLeft | Qt::AlignVCenter);
    case kIsFolderRole:
      return _sort.IsItem_Folder(real);
    case kRealIndexRole:
      return (uint)real;
  }
  return QVariant();
}

// file-system folders give the lstat() mode; archives give the stored POSIX
// mode, or only the link target (kpidSymLink) for formats without modes
bool FolderModel::IsItemLink(UInt32 realIndex) const
{
  NCOM::CPropVariant prop;
  if (_folder->GetProperty(realIndex, kpidPosixAttrib, &prop) == S_OK && prop.vt == VT_UI4)
    return S_ISLNK(prop.ulVal);
  prop.Clear();
  return _folder->GetProperty(realIndex, kpidSymLink, &prop) == S_OK
      && prop.vt == VT_BSTR && prop.bstrVal && prop.bstrVal[0] != 0;
}

QVariant FolderModel::headerData(int section, Qt::Orientation orientation, int role) const
{
  if (orientation != Qt::Horizontal || section < 0 || section >= _columns.size())
    return QVariant();
  if (role == Qt::DisplayRole)
    return _columns[section].Name;
  if (role == Qt::TextAlignmentRole)
    return IsSizeProp(_columns[section].ID) ? QVariant(Qt::AlignRight | Qt::AlignVCenter) : QVariant(Qt::AlignLeft | Qt::AlignVCenter);
  return QVariant();
}
