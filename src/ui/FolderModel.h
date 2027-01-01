// FolderModel.h -- table model over an IFolderFolder, the Qt counterpart of
// 7zFM's virtual list view: cells are read from the folder on demand.

#ifndef Z7QT_FOLDER_MODEL_H
#define Z7QT_FOLDER_MODEL_H

#include "Common/Common.h"
#include "Common/MyCom.h"
#include "7zip/UI/FileManager/IFolder.h"

#include "ItemSort.h"

#include <QAbstractTableModel>
#include <QHash>
#include <QVector>

// While an operation runs on a worker thread (open, extract, update...),
// the folder objects must not be queried from the GUI thread: an archive
// being updated is reopened underneath. Upstream 7zFM does the same with
// CPanel::CDisableNotify. The model then paints what it painted before.
void FolderAccess_Block();
void FolderAccess_Unblock();
bool FolderAccess_IsBlocked();

// the ".." row's real index, as upstream's kParentIndex
const UInt32 kParentIndex = (UInt32)(Int32)-1;

class FolderModel : public QAbstractTableModel
{
  Q_OBJECT
public:
  struct CColumn
  {
    PROPID ID;
    QString Name;
    bool IsRaw;
  };

  explicit FolderModel(QObject *parent = nullptr);

  // (folder) must have LoadItems() done. Keeps the current sort column if
  // the new folder has it. (showDots): a ".." row first, which goes up
  // (upstream's "Show .. item"); it can be focused but not selected.
  void SetFolder(IFolderFolder *folder, bool showDots = false);
  void Reload();   // after folder->LoadItems()
  // folder->LoadItems() for the same folder. The items still there keep their
  // indexes, so the views keep the selection and where it was started.
  HRESULT Refresh();
  void Clear();
  void UpdateCells();   // read them again, for the same items

  int rowCount(const QModelIndex &parent = QModelIndex()) const override;
  int columnCount(const QModelIndex &parent = QModelIndex()) const override;
  QVariant data(const QModelIndex &index, int role) const override;
  QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
  Qt::ItemFlags flags(const QModelIndex &index) const override;
  bool setData(const QModelIndex &index, const QVariant &value, int role) override;
  void SetEditable(bool on) { _editable = on; }

signals:
  // in-place rename of the Name column (the panel runs the operation)
  void RenameRequested(UInt32 realIndex, const QString &newName);

public:

  // 7zFM ordering: folders first, then by column; same click toggles.
  void SortByColumn(int column);
  void SortBy(PROPID propID);   // the same by property
  // a column, or what the View menu sorts by without one: the extension
  // (Type) and the folder's own order (kpidNoProperty, Unsorted)
  bool CanSortBy(PROPID propID) const;
  void SortByPropID(PROPID propID, bool ascending);
  int SortColumn() const;
  bool SortAscending() const { return _sort.Ascending; }
  PROPID SortPropID() const { return _sort.SortID; }

  UInt32 RealIndex(int row) const { return _rows[row]; }
  bool IsParentRow(int row) const { return row >= 0 && row < _rows.size() && _rows[row] == kParentIndex; }
  int NumParentRows() const { return _dots ? 1 : 0; }
  int RowOfRealIndex(UInt32 realIndex) const;
  int RowOfRelPath(const UString &relPath) const;
  UString ItemName(int row) const { return IsParentRow(row) ? UString(L"..") : _sort.GetItemName(_rows[row]); }
  // with the folders below this one that hold it, in the flat view: names
  // alone aren't unique there
  UString ItemRelPath(int row) const;
  // the time columns' kTimestampPrintLevel_*
  void SetTimestampLevel(int level) { _timestampLevel = level; UpdateCells(); }
  // "Show real file icons": of the files on disk, not by name (slower)
  void SetRealIcons(bool on);
  int TimestampLevel() const { return _timestampLevel; }
  bool IsFolder(int row) const { return IsParentRow(row) || _sort.IsItem_Folder(_rows[row]); }
  UInt64 ItemSize(int row) const;
  UString ItemModifiedTime(int row) const;   // as its column has it, shown or not
  const QVector<CColumn> &Columns() const { return _columns; }
  int ColumnOfPropID(PROPID id) const;

  enum { kIsFolderRole = Qt::UserRole + 1, kRealIndexRole };

private:
  QVariant DataImpl(const QModelIndex &index, int role) const;
  void LoadColumns();
  void Sort();
  void FillRows();
  bool IsItemLink(UInt32 realIndex) const;

  CMyComPtr<IFolderFolder> _folder;
  CSortContext _sort;
  QVector<CColumn> _columns;
  QVector<UInt32> _rows;
  bool _isDevicesFolder = false;
  bool _realIcons = false;
  UString _fsPrefix;  // the path of a folder on disk
  bool _dots = false;
  bool _editable = false;
  int _timestampLevel;
  mutable QHash<quint64, QVariant> _cache;  // (row, column, role) -> last value
};

#endif
