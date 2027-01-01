// Panel.h -- the file list panel: Qt port of upstream FileManager CPanel
// (Panel.cpp, PanelFolderChange.cpp, PanelItemOpen.cpp, PanelItems.cpp,
// PanelSelect.cpp, PanelKey.cpp). Navigation and Open Inside follow
// upstream line by line; in particular a nested item is opened from the
// parent's IInArchiveGetStream stream when possible, without extraction.

#ifndef Z7QT_PANEL_H
#define Z7QT_PANEL_H

#include "Common/Common.h"
#include "Common/MyCom.h"
#include "Windows/FileFind.h"
#include "7zip/UI/FileManager/IFolder.h"
#include "7zip/UI/FileManager/ViewSettings.h"

#include "FolderOps.h"

#include <QElapsedTimer>
#include <QItemSelectionModel>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <QWidget>

#include <functional>
#include <memory>

class DndExtract;
class QComboBox;
class QFrame;
class QPushButton;
class QLabel;
class QMimeData;
class QDropEvent;
class QRubberBand;
class QListView;
class QStackedWidget;
class QToolButton;
class QTemporaryDir;
class QTreeView;
class QVariant;
class QAbstractItemView;
class FolderModel;
class UiHooksQt;

// upstream CTempFileInfo
struct CTempFileInfo
{
  UInt32 FileIndex = (UInt32)(Int32)-1;
  UString RelPath;
  FString FolderPath;
  FString FilePath;
  NWindows::NFile::NFind::CFileInfo FileInfo;
  bool NeedDelete = false;
};

// upstream CFolderLink
struct CFolderLink: public CTempFileInfo
{
  bool IsVirtual = false;
  bool UsePassword = false;
  CMyComPtr<IFolderFolder> ParentFolder; // can be NULL, if parent is FS folder (in _parentFolders[0])
  UString ParentFolderPath; // including tail slash (doesn't include paths parts of parent in next level)
  UString Password;
  UString VirtualPath; // without tail slash
  std::shared_ptr<QTemporaryDir> TempDir; // keeps an extracted temp file alive
  bool InnerTar = false; // 7zfm-qt: the tar of a .tar.gz etc., opened by OpenInnerTar()
};

class CVirtFileSystem;

class CProgressSync;

// upstream CCopyToOptions
struct CCopyToOptions
{
  bool streamMode = false;
  bool moveMode = false;
  bool testMode = false;
  bool includeAltStreams = true;
  bool replaceAltStreamChars = false;
  bool showErrorMessages = false;

  bool waitMode = false;            // no progress window for the first 0.5 s

  UString folder;
  UStringVector hashMethods;

  CVirtFileSystem *VirtFileSystemSpec = NULL;

  // 7zfm-qt: set while it runs
  CProgressSync **sync = NULL;
  // for this folder's items, not the panel's
  IFolderOperations *folderOperations = NULL;
  // and to the programs that read them from a DragFolder
  const struct CDragItems *drag = NULL;
};

// The items of a drag, as DragFolder::SetItems got them.
struct CDragItems
{
  struct CRef
  {
    CMyComPtr<IFolderFolder> Folder;
    UInt32 Index = 0;
  };
  int Id = 0;
  // all are extracted in one go, as a file needs the ones before it (a solid
  // archive); else each when it's read
  bool OneGo = false;
  std::vector<CRef> Refs;
};

struct COpenResult
{
  bool ArchiveIsOpened = false;
  bool Encrypted = false;
  UString ErrorMessage;
};

// upstream CSelectedState
// (names are GetItemRelPath's)
struct CSelectedState
{
  int FocusedItem = -1;
  bool FocusedName_Defined = false;
  bool SelectFocused = true;
  bool CalledFromTimer = false;
  UString FocusedName;
  UStringVector SelectedNames;
};

class Panel : public QWidget
{
  Q_OBJECT
public:
  explicit Panel(QWidget *parent = nullptr);
  ~Panel() override;

  // ---- navigation (PanelFolderChange.cpp) ----
  HRESULT BindToPath(const UString &fullPath, const UString &arcFormat, COpenResult &openRes);
  HRESULT BindToPathAndRefresh(const UString &path);
  HRESULT BindToStartPath(const UString &path, const UString &arcFormat = UString());
  void OpenParentFolder();
  void OpenRootFolder();
  void CloseOpenFolders();
  void RefreshListCtrl();
  void RefreshListCtrl(const CSelectedState &state);
  void RefreshListCtrl_SaveFocused();
  // View > Auto Refresh: a folder of the file system is listed again when
  // something in it changes (upstream CPanel::OnTimer)
  bool AutoRefresh() const { return _autoRefresh; }
  void SetAutoRefresh(bool on) { _autoRefresh = on; }

  // ---- opening items (PanelItemOpen.cpp, PanelItems.cpp) ----
  void OpenSelectedItems(bool tryInternal);
  void OpenFocusedItemAsInternal(const wchar_t *type = NULL);
  void OpenItem(unsigned index, bool tryInternal, bool tryExternal, const wchar_t *type = NULL);
  void OpenFolder(unsigned index);
  void OpenFocusedItemOutside();          // Shift+Enter
  void OpenOutside(const UString &path) { StartApplication(path, false, false); }
  void EditItem(bool useEditor);          // F3 (view; a folder's size) / F4 (edit)

  // ---- copy / extract / test (PanelCopy.cpp, PanelOperations.cpp) ----
  HRESULT CopyTo(CCopyToOptions &options, const CRecordVector<UInt32> &indices,
      UStringVector *messages, bool &usePassword, UString &password,
      const UStringVector *filePaths = NULL);
  // F5 / F6 (upstream CApp::OnCopy): to destPanel's folder, which is this
  // panel with one panel; copyToSame (Shift+F5/F6) copies the focused item
  // under a new name
  void CopyToPanel(Panel &destPanel, bool moveMode, bool copyToSame);
  void OpenSubFolderIn(Panel &destPanel);  // Alt+Left/Right (CApp::OnSetSubFolder)
  void TestArchives();
  void ExtractArchives();                 // toolbar "Extract"
  void AddToArchive();                    // toolbar "Add"
  // full paths in the list's order. (outermost): without what is in a selected
  // folder, as the flat view may have both
  // (withCursor): in the alternative selection mode the cursor's, if none is
  void GetSelectedFsPaths(UStringVector &paths, bool outermost = false, bool withCursor = true) const;

  // ---- operations (PanelOperations.cpp) ----
  void DeleteItems(bool toTrash);         // Del / Shift+Del
  void RenameFile();                      // F2
  void RenameFocused(const QString &newName);
  void CreateFolder();                    // F7
  void CreateFile();                      // Ctrl+N
  void ChangeComment();                   // Ctrl+Z
  // before the program ends: asks for each changed nested archive, as leaving
  // it does; false: one couldn't be written back
  bool WriteBackNested();
  // (folder): another one on disk than the panel's
  void DropFiles(const QStringList &paths, bool moveMode, const UString &folder = UString());
  void Link();                            // upstream CApp::Link
  void CalculateCrc(const char *methodName);  // upstream CApp::CalculateCrc
  void Split();                           // upstream CApp::Split
  void Combine();                         // upstream CApp::Combine
  bool CanModify() const;   // as far as the folder and the archives around it go
  UString GetFsPathPublic() const { return GetFsPath(); }
  bool IsFSFolderPublic() const { return IsFSFolder(); }

  // ---- selection (PanelSelect.cpp) ----
  void SelectAll(bool select);
  void InvertSelection();
  void SelectByMask(bool select);  // Num+ / Num- dialog
  void SelectByType(bool select);  // Alt+Num+ / Alt+Num-: as the focused item
  void CopyNames();                // Ctrl+C: the selected items' names, as text

  // alternative selection mode: the views' calls
  bool IsAltSelection() const { return _altSelection; }
  bool IsAltCursor(int row) const;
  bool IsAltMarked(int row) const;
  QColor AltMarkColor(const QPalette &palette) const;
  QBrush AltRowBrush(int row, const QPalette &palette) const;
  void AltCursorKey(const QModelIndex &from, const QKeyEvent *e);
  void SetCursorSelected(bool on);
  Qt::KeyboardModifiers ClickModifiers;  // of the last release of a button

  // what the items' context menu needs to know (upstream CFileMenu)
  struct CItemMenuState
  {
    unsigned NumItems;   // selected, or the focused one if asked for
    unsigned NumSelected;
    bool OnParentItem;   // no item, but the ".." one has the focus
    bool ThereAreDirs;
    bool IsFs;           // a file-system folder, not in an archive
    bool ReadOnly;
    bool IsHash;         // a checksum file opened as an archive
  };
  CItemMenuState GetItemMenuState(bool useFocused = false) const;
  void ShowItemMenu(const QContextMenuEvent *e);  // NULL: from the keyboard
  void OpenSelectedAsArchive(const wchar_t *type = NULL);

  // with no item selected: the focused one's too, or only the folder's
  void Properties(bool useFocused = true);
  void StartDrag(bool right = false);      // drag selected items out, with that mouse button
  // ---- drops on the panel (PanelDrop.cpp); (view): on its items ----
  void DragEntered(QDropEvent *e);
  void DragOver(QDropEvent *e, QAbstractItemView *view);
  void DragScrolled(QAbstractItemView *view);
  void DragLeft();
  void Drop(QDropEvent *e, QAbstractItemView *view);
  void DropForArchive(QDropEvent *e);      // on the window beside the panels
  static bool HasDroppableFiles(const QDropEvent *e);
  static Panel *DragSource() { return s_dragSource; }   // while one of ours goes on
  static void SetDragSource(Panel *source, bool right) { s_dragSource = source; s_dragIsRight = right; }
  QMimeData *CreateDragData();             // StartDrag's data (tests use it too)
  bool DragsArchiveItems() const { return _drag != nullptr; }
  void DragWasDropped();                   // on another program
  // the archive that another program copies dragged files from now, if any
  QString CopiedArchive() const;
  bool IsExtractingDrag() const { return _dragSync != NULL; }  // into such copies
  void StopDrags();
  bool DragItemsExtracted() const { return _drag && _drag->Extracted; }  // tests
  QStringList ExtractDraggedItems();       // to the temp folder, for a drop on the other panel
  void SelectByName(const QString &name);  // focus + select one item
  void SetViewMode(int mode);  // 0 large icons, 1 small icons, 2 list, 3 details
  void ApplySettings();        // upstream CFmSettings (Options > Settings)
  // after Options > Language: the panel's own texts, then the list (column
  // names), as upstream's RefreshAllPanels does
  void Retranslate();
  void SetFlatMode(bool flat); // View > Flat View
  bool FlatMode() const { return _flatMode; }
  // the one for archives is saved, as upstream; set it before one is opened
  void SetFlatModeForArc(bool flat) { _flatModeForArc = flat; }
  bool FlatModeForArc() const { return _flatModeForArc; }
  bool CanFlat() const;        // archives and file-system folders
  int ViewMode() const { return _viewMode; }
  void SortBy(PROPID propID);  // View > Name ... Unsorted; again: the other way
  PROPID SortPropID() const;
  void SetTimestampLevel(int level);  // View > the date: kTimestampPrintLevel_*
  int TimestampLevel() const;
  void FocusAddressBar();
  void ShowAddressList();      // Alt+F1, Alt+F2: with the history open
  void FocusList();

  UString CurrentFolderPrefix() const { return _currentFolderPrefix; }
  bool IsArchiveOpen() const { return !_parentFolders.isEmpty(); }
  int ArchiveDepth() const { return _parentFolders.size(); }

  // realIndex of every selected item, as upstream. A folder opens with its
  // first item focused but not selected, so what changes or checks files
  // must not take the focused item for a selected one.
  void Get_ItemIndices_Operated(CRecordVector<UInt32> &indices) const;
  // the same, or every item if none is selected (upstream's name)
  void Get_ItemIndices_OperSmart(CRecordVector<UInt32> &indices) const;
  // 7zfm-qt: the same, or the focused item if none is selected: for Enter,
  // and for what only shows the item or asks about it first
  void Get_ItemIndices_OperatedOrFocused(CRecordVector<UInt32> &indices) const;

  IFolderFolder *Folder() const { return _folder; }
  UiHooksQt *Ui() const { return _ui; }

  // column layout per folder type (upstream SaveListViewInfo / InitColumns)
  void SaveListViewInfo();
  QStringList History() const;
  void SetHistory(const QStringList &paths);
  void AddHistoryItem(const QString &path); // most recent first

signals:
  void FolderChanged(const QString &path);
  // upstream CPanelCallback, for the other panel (MainWindow)
  void TabPressed();
  void SetSameFolderRequested();          // Alt+Up
  void SetSubFolderRequested();           // Alt+Left / Alt+Right
  void FavoriteRequested(int index, bool set);  // Right Ctrl[+Shift]+0..9
  void CopyRequested();                   // Extract, inside an archive
  void ItemMenuRequested(const QPoint &globalPos);

protected:
  bool eventFilter(QObject *obj, QEvent *ev) override;
  void dragEnterEvent(QDragEnterEvent *e) override;
  void dragMoveEvent(QDragMoveEvent *e) override;
  void dragLeaveEvent(QDragLeaveEvent *e) override;
  void dropEvent(QDropEvent *e) override;

private:
  friend class CPanelSplitAdapter;
  // upstream helpers
  void SetNewFolder(IFolderFolder *newFolder);
  void ReleaseFolder();
  void SetToRootFolder();
  bool CloseOneLevel();   // false: what was changed in it couldn't be written back
  void LoadFullPath();
  void LoadFullPathAndShow();
  UString GetFsPath() const;
  bool IsFSFolder() const;
  bool IsRootFolder() const;
  bool IsFSDrivesFolder() const;
  bool IsNetFolder() const;
  UString GetNetItemUrl(unsigned index) const;  // in such a folder
  UString GetFolderTypeID() const;

  HRESULT OpenAsArc(IInStream *inStream, const CTempFileInfo &tempFileInfo,
      const UString &virtualFilePath, const UString &arcFormat, COpenResult &openRes);
  HRESULT OpenAsArc_Msg(IInStream *inStream, const CTempFileInfo &tempFileInfo,
      const UString &virtualFilePath, const UString &arcFormat);
  HRESULT OpenAsArc_Name(const UString &relPath, const UString &arcFormat);
  HRESULT OpenAsArc_Index(unsigned index, const wchar_t *type);
  void OpenItemInArchive(unsigned index, bool tryInternal, bool tryExternal,
      bool editMode, bool useEditor, const wchar_t *type);
  std::shared_ptr<QTemporaryDir> CreateTempDir();
  bool StartApplication(const UString &path, bool editMode, bool useEditor);
  HRESULT BindToNestedPath(UString &path);
  bool NewNestedTemp(unsigned index, CTempFileInfo &tfi, std::shared_ptr<QTemporaryDir> &dir);
  bool OpenInnerTar();
  bool AskWriteBack(const CFolderLink &link);  // false: it failed

  UString GetItemsInfoString(const CRecordVector<UInt32> &indices);
  void GetFilePaths(const CRecordVector<UInt32> &indices, UStringVector &paths, bool allowFolders = false) const;
  UString GetItemName(unsigned realIndex) const;
  UString GetItemRelPath(unsigned realIndex) const;
  bool IsItem_Folder(unsigned realIndex) const;
  UInt64 GetItemSize(unsigned realIndex) const;

  void SaveSelectedState(CSelectedState &s) const;
  int FocusedRealIndex() const;

  void MessageBox_Error(const UString &message);
  void MessageBox_Error_HRESULT(HRESULT res);

  QAbstractItemView *CurrentView() const;
  void OnActivated();
  void OnAddressEntered();
  void InitColumns();
  void ShowHeaderMenu(const QPoint &pos);
  void ShowSortIndicator();
  int TimeColumnWidth() const;
  void SelectRows(const std::function<bool(int row)> &match, bool select);

  // '\' in the paths of a zip made on Unix, shown as folders
  // (src/formats/WinPathZip.cpp): a bar above the list says so, as
  // Dolphin's message bars do, and Revert keeps them as names
  QFrame *_notice;
  QLabel *_noticeText;
  QPushButton *_noticeRevert;
  QToolButton *_noticeClose;
  QToolButton *_upButton;
  void SetTexts();
  void UpdateNotice();
  void UpdateStatus();
  QModelIndexList OperatedRows(bool withCursor = true) const;
  void SetAltSelection(bool on);
  void UpdateCursor();
  void MarkRows(int row1, int row2, QItemSelectionModel::SelectionFlags command);
  void AltClick(int row, Qt::KeyboardModifiers mods);
  void StyleNotice();
  void KeepBackslashes();

  CMyComPtr<IFolderFolder> _folder;
  CMyComPtr<IFolderOperations> _folderOperations;
  QVector<CFolderLink> _parentFolders;
  UString _currentFolderPrefix;

  UiHooksQt *_ui;
  FolderModel *_model;
  QComboBox *_address;
  QLabel *_status[4] = {};  // the status bar's parts
  QStackedWidget *_stack;
  QTreeView *_details;
  QListView *_list;
  QItemSelectionModel *_selection;
  int _viewMode = 3;
  UString _typeIDString;
  CListViewInfo _listViewInfo;
  bool _needSaveInfo = false;
  bool _singleClick = false;
  bool _altSelection = false;    // "Alternative selection mode"
  bool _cursorSelected = false;  // there: whether it is for commands too
  bool _markDefined = false, _markSelect = false;  // while Shift is held
  QPersistentModelIndex _markStart;  // the last click without Shift
  bool _showDots = false;   // "Show .. item"
  bool _flatMode = false;          // of the two below, the one in use
  bool _flatModeForArc = false;
  bool _flatModeForDisk = false;
  HRESULT LoadItems();
  void RemoveItemsInFolders(CRecordVector<UInt32> &indices) const;
  bool _autoRefresh = true;
  QElapsedTimer _sinceRefresh;
  qint64 _refreshPause = 0;   // after the last automatic refresh, in ms
  void OnTimer();
  QVector<std::shared_ptr<QTemporaryDir>> _externalTemps; // files opened in other apps

  // Drag out of an archive. Like 7zFM, nothing is extracted when the drag
  // starts. KDE's targets call DndExtract on the drop, and the items are
  // extracted straight to the destination. Others get paths in a DragFolder,
  // and the items are extracted into their reads.
  struct CDragOut
  {
    CRecordVector<UInt32> Indices;   // the items of Folder
    CMyComPtr<IFolderFolder> Folder;
    std::shared_ptr<QTemporaryDir> Temp;
    QStringList Files;               // the temp copies
    bool Extracted = false;
    int FolderId = 0;                // in DragFolder, 0 if it can't be used
    unsigned Stamp = 0;              // of the archive's items
    bool IsFlat = false;
    QString Archive;                 // for messages
    bool UsePassword = false;
    UString Password;
    std::unique_ptr<CDragItems> Items;
  };
  struct CDragJob
  {
    std::shared_ptr<CDragOut> Drag;
    QString Dest;                    // empty: to the temp folder
  };
  void AddDragJob(const CDragJob &job);
  void RunDragJobs();
  bool ExtractDrag(CDragOut &drag, CCopyToOptions &options);
  bool ExtractDragToTemp(CDragOut &drag);
  void ServeDrag(CDragOut &drag);
  void CopyDragTo(const CDragOut &drag, const QString &dest);
  DndExtract *_dndExtract = nullptr;
  std::shared_ptr<CDragOut> _drag;   // the last one, of an archive's items
  QList<CDragJob> _dragJobs;
  bool _dragJobRunning = false;
  CProgressSync *_dragSync = NULL;   // of the extraction into a DragFolder
  bool _inDrag = false;

  // PanelDrop.cpp
  struct CDrop
  {
    enum { kNone, kCopy, kMove, kArchive, kAsk };
    int Type = kNone;
    UString Folder;   // on disk
    int Row = -1;     // its item, if it isn't the panel's own folder
  };
  static QPointer<Panel> s_dragSource;
  static bool s_dragIsRight;
  CDrop GetDrop(const QDropEvent *e, QAbstractItemView *view);
  UString DropFolder(QAbstractItemView *view, const QPoint &pos, int &row) const;
  void ShowDropRow(QAbstractItemView *view, int row);
  void RunDrop(const CDrop &drop, const QStringList &paths, const QPoint &globalPos);
  int AskDropType(const QPoint &globalPos);
  void CompressFilesTo(const UStringVector &names, const UString &folder, bool startProcess);
  bool CanDropIn(const UString &folder);
  bool _dropIsRight = false;
  QAbstractItemView *_dropView = nullptr;  // that a drag is over, and where
  QPoint _dropPos;
  QStringList _dropPaths;            // of a panel's own drag
  UString _dropChecked;              // whether the files can go to this folder
  bool _dropCanGo = false;
  QPointer<QRubberBand> _dropMark;   // around the folder they would go to

  // files from archives being edited in other applications (upstream
  // CTmpProcessInfo): written back on change, like 7zFM
  struct CExternalEdit
  {
    std::shared_ptr<QTemporaryDir> TempDir;
    QString FilePath;
    UInt32 Index;
    CMyComPtr<IFolderOperations> FolderOperations;
    bool CanModify;
    UString RelPath;
    UString FullVirtPath;
    bool UsePassword;
    UString Password;
    qint64 Size;
    qint64 MTimeMs;
  };
  QVector<CExternalEdit> _edits;
  class QFileSystemWatcher *_watcher = nullptr;
  bool _askingWriteBack = false;
  bool _reportNotArchive = false; // OpenSelectedAsArchive(): say so, as a new window of upstream's does
  bool _quietOpenErrors = false; // OpenInnerTar(): not a tar after all is no error
  bool _extractNested = false;   // OpenInnerTar(): extract it rather than open it in place
  bool _destroying = false;
  void WatchExternalEdit(const CExternalEdit &e);
  void OnExternalFileChanged(const QString &path);
  void OnRenameRequested(UInt32 realIndex, const QString &newName);
  CFolderOpPassword CurrentPassword() const;
  void StorePassword(const CFolderOpPassword &pw);
};

#endif
