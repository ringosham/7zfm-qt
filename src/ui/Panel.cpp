// Panel.cpp -- see Panel.h. Function names and control flow follow upstream
// CPanel so the two can be compared side by side.

#include "Panel.h"

#include "Common/Defs.h"
#include "Common/IntToString.h"
#include "Common/StringConvert.h"
#include "Common/Wildcard.h"
#include "Windows/FileDir.h"
#include "Windows/FileName.h"
#include "Windows/PropVariant.h"
#include "Windows/PropVariantConv.h"
#include "Windows/System.h"
#include "Windows/TimeUtils.h"

#include "7zip/PropID.h"
#include "7zip/Archive/IArchive.h"
#include "7zip/UI/FileManager/FormatUtils.h"
#include "7zip/UI/FileManager/LangUtils.h"
#include "7zip/UI/FileManager/resource.h"
#include "7zip/UI/FileManager/ProgressDialog2Res.h"
#include "7zip/UI/GUI/ExtractRes.h"
#include "7zip/UI/Common/ExtractingFilePath.h"
#include "7zip/UI/FileManager/RegistryUtils.h"
#include "7zip/Common/StreamObjects.h"

#include "Agent.h"

#include "ExtractCallback.h"
#include "FolderOps.h"

#include "DesktopLaunch.h"
#include "DndExtract.h"

#include "FileFolderPluginOpen.h"
#include "FolderModel.h"
#include "IconProvider.h"
#include "ListFormat.h"
#include "Messages.h"
#include "PanelProperties.h"
#include "PropertiesDialog.h"
#include "QtConv.h"
#include "RootFolder.h"
#include "UiHooksQt.h"
#include "UiLang.h"

#include <QApplication>
#include <QComboBox>
#include <QFileInfo>
#include <QGuiApplication>
#include <QDateTime>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QTimer>
#include <QMimeData>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QDir>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLibraryInfo>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMetaMethod>
#include <QMessageBox>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>
#include <QVersionNumber>

#include <dlfcn.h>

#ifdef Z7QT_HAVE_XCB
#include <xcb/xcb.h>
#endif

using namespace NWindows;
using namespace NFile;
using namespace NFind;

static UString GetFolderPath(IFolderFolder *folder)
{
  {
    NCOM::CPropVariant prop;
    if (folder->GetFolderProperty(kpidPath, &prop) == S_OK)
      if (prop.vt == VT_BSTR)
        return (wchar_t *)prop.bstrVal;
  }
  return UString();
}

namespace {

// the views forward drag starts to the panel (upstream PanelDrag.cpp)
template <class TBase>
class CDragView : public TBase
{
public:
  Panel *Owner = nullptr;
  CDragView() { this->setAcceptDrops(true); this->setDropIndicatorShown(false); }
protected:
  void startDrag(Qt::DropActions) override
  {
    if (Owner)
      Owner->StartDrag();
  }
  bool Accepts(const QDropEvent *e) const
  {
    // not our own items, and only local files
    return Owner && Owner->CanModify() && e->source() != this
        && e->mimeData()->hasUrls() && !e->mimeData()->urls().isEmpty()
        && e->mimeData()->urls().first().isLocalFile();
  }
  void dragEnterEvent(QDragEnterEvent *e) override
  {
    if (Accepts(e)) e->acceptProposedAction(); else e->ignore();
  }
  void dragMoveEvent(QDragMoveEvent *e) override
  {
    if (Accepts(e))
    {
      e->setDropAction((e->modifiers() & Qt::ShiftModifier) ? Qt::MoveAction : Qt::CopyAction);
      e->accept();
    }
    else
      e->ignore();
  }
  void dropEvent(QDropEvent *e) override
  {
    if (!Accepts(e))
    {
      e->ignore();
      return;
    }
    QStringList paths;
    for (const QUrl &u : e->mimeData()->urls())
      if (u.isLocalFile())
        paths << u.toLocalFile();
    const bool move = (e->modifiers() & Qt::ShiftModifier) != 0;
    e->setDropAction(move ? Qt::MoveAction : Qt::CopyAction);
    e->accept();
    // run after the drag has finished (the operation shows dialogs)
    QPointer<Panel> owner = Owner;
    QTimer::singleShot(0, Owner, [owner, paths, move]() { if (owner) owner->DropFiles(paths, move); });
  }
};

}

Panel::Panel(QWidget *parent): QWidget(parent)
{
  _ui = new UiHooksQt(this);
  _model = new FolderModel(this);

  auto *up = _upButton = new QToolButton;
  up->setIcon(QIcon::fromTheme(QStringLiteral("go-up"), style()->standardIcon(QStyle::SP_FileDialogToParent)));
  up->setAutoRaise(true);
  connect(up, &QToolButton::clicked, this, [this]() { OpenParentFolder(); });

  _address = new QComboBox;
  _address->setEditable(true);
  _address->setInsertPolicy(QComboBox::NoInsert);
  _address->setMaxVisibleItems(20);
  _address->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  connect(_address->lineEdit(), &QLineEdit::returnPressed, this, &Panel::OnAddressEntered);
  connect(_address, &QComboBox::activated, this, [this](int) { OnAddressEntered(); });

  auto *details = new CDragView<QTreeView>;
  details->Owner = this;
  _details = details;
  connect(_model, &FolderModel::RenameRequested, this, &Panel::OnRenameRequested);
  _details->setRootIsDecorated(false);
  _details->setUniformRowHeights(true);
  _details->setAllColumnsShowFocus(true);
  _details->setSelectionMode(QAbstractItemView::ExtendedSelection);
  _details->setSelectionBehavior(QAbstractItemView::SelectRows);
  _details->setEditTriggers(QAbstractItemView::NoEditTriggers);
  _details->setDragEnabled(true);
  _details->setEditTriggers(QAbstractItemView::NoEditTriggers);
  _details->setModel(_model);
  _details->header()->setSectionsClickable(true);
  _details->header()->setSortIndicatorShown(true);
  _details->header()->setStretchLastSection(false);
  _details->header()->setSectionsMovable(true);
  _details->header()->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(_details->header(), &QHeaderView::customContextMenuRequested, this, &Panel::ShowHeaderMenu);
  connect(_details->header(), &QHeaderView::sectionClicked, this, [this](int section) {
    _model->SortByColumn(section);
    _details->header()->setSortIndicator(_model->SortColumn(),
        _model->SortAscending() ? Qt::AscendingOrder : Qt::DescendingOrder);
    if (CurrentView()->currentIndex().isValid())
      CurrentView()->scrollTo(CurrentView()->currentIndex());
  });

  auto *list = new CDragView<QListView>;
  list->Owner = this;
  _list = list;
  _list->setModel(_model);
  _list->setUniformItemSizes(true);
  _list->setSelectionMode(QAbstractItemView::ExtendedSelection);
  _list->setEditTriggers(QAbstractItemView::NoEditTriggers);
  _list->setDragEnabled(true);
  _list->setResizeMode(QListView::Adjust);

  // one selection model shared by both views, so switching views keeps it
  _selection = _details->selectionModel();
  _list->setSelectionModel(_selection);
  connect(_selection, &QItemSelectionModel::selectionChanged, this, [this]() { emit StatusChanged(); });
  connect(_selection, &QItemSelectionModel::currentChanged, this, [this]() { emit StatusChanged(); });

  for (QAbstractItemView *v : { (QAbstractItemView *)_details, (QAbstractItemView *)_list })
  {
    v->installEventFilter(this);
    connect(v, &QAbstractItemView::activated, this, [this](const QModelIndex &) { OnActivated(); });
    connect(v, &QAbstractItemView::clicked, this, [this](const QModelIndex &) {
      if (_singleClick && !(QApplication::keyboardModifiers() & (Qt::ShiftModifier | Qt::ControlModifier)))
        OnActivated();
    });
  }

  _stack = new QStackedWidget;
  _stack->addWidget(_list);
  _stack->addWidget(_details);
  _stack->setCurrentWidget(_details);
  ApplySettings();

  auto *top = new QHBoxLayout;
  top->setContentsMargins(0, 0, 0, 0);
  top->addWidget(up);
  top->addWidget(_address);

  // the notice bar (UpdateNotice), hidden until an archive needs it
  _notice = new QFrame;
  _notice->setObjectName(QStringLiteral("z7qtNotice"));
  auto *icon = new QLabel;
  icon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-information"),
      style()->standardIcon(QStyle::SP_MessageBoxInformation)).pixmap(22, 22));
  _noticeText = new QLabel;
  _noticeText->setWordWrap(true);
  _noticeText->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  auto *revert = _noticeRevert = new QPushButton;
  revert->setObjectName(QStringLiteral("z7qtNoticeRevert"));
  connect(revert, &QPushButton::clicked, this, [this]() { KeepBackslashes(); });
  auto *close = _noticeClose = new QToolButton;
  close->setIcon(QIcon::fromTheme(QStringLiteral("dialog-close"),
      style()->standardIcon(QStyle::SP_TitleBarCloseButton)));
  close->setAutoRaise(true);
  close->setObjectName(QStringLiteral("z7qtNoticeClose"));
  connect(close, &QToolButton::clicked, this, [this]() {
    CMyComPtr<IArchiveFolderInternal> afi;
    if (_folder)
      _folder.QueryInterface(IID_IArchiveFolderInternal, &afi);
    CAgentFolder *f = NULL;
    if (afi && afi->GetAgentFolder(&f) == S_OK && f)
      (_noticeRevert->isHidden() ? f->_agentSpec->Z7Qt_WarningNoticeClosed :
          f->_agentSpec->Z7Qt_BackslashNoticeClosed) = true;
    _notice->hide();
  });
  auto *noticeLay = new QHBoxLayout(_notice);
  noticeLay->setContentsMargins(8, 4, 4, 4);
  noticeLay->addWidget(icon, 0, Qt::AlignVCenter);
  noticeLay->addWidget(_noticeText, 1);
  noticeLay->addWidget(revert, 0, Qt::AlignVCenter);
  noticeLay->addWidget(close, 0, Qt::AlignVCenter);
  _notice->hide();
  StyleNotice();
  SetTexts();

  auto *lay = new QVBoxLayout(this);
  lay->setContentsMargins(0, 0, 0, 0);
  lay->setSpacing(2);
  lay->addLayout(top);
  lay->addWidget(_notice);
  lay->addWidget(_stack);
}

// the panel's own texts, in the current language
void Panel::SetTexts()
{
  _upButton->setToolTip(UiStringPlain(IDM_OPEN_PARENT_FOLDER) + QStringLiteral(" (Backspace)"));
  UpdateNotice();
  _noticeRevert->setText(UiString(IDS_Z7QT_REVERT));
  _noticeRevert->setToolTip(UiString(IDS_Z7QT_KEEP_BACKSLASHES));
  _noticeClose->setToolTip(UiStringPlain(IDS_CLOSE));
}

void Panel::Retranslate()
{
  SetTexts();
  if (_folder)
    RefreshListCtrl_SaveFocused();
}

// Dolphin's (KMessageWidget's) information style: the highlight colour,
// faint behind the text and as the border
void Panel::StyleNotice()
{
  const QColor c = palette().color(QPalette::Highlight);
  QColor bg = c;
  bg.setAlphaF(0.2);
  _notice->setStyleSheet(QStringLiteral(
      "QFrame#z7qtNotice { background-color: rgba(%1, %2, %3, %4); "
      "border: 1px solid %5; border-radius: 4px; }")
      .arg(bg.red()).arg(bg.green()).arg(bg.blue()).arg(bg.alphaF())
      .arg(c.name()));
}

static CAgentFolder *AgentFolderOf(IUnknown *folder)
{
  if (!folder)
    return NULL;
  CMyComPtr<IArchiveFolderInternal> afi;
  folder->QueryInterface(IID_IArchiveFolderInternal, (void **)&afi);
  CAgentFolder *f = NULL;
  if (!afi || afi->GetAgentFolder(&f) != S_OK)
    return NULL;
  return f;
}

void Panel::UpdateNotice()
{
  const CAgentFolder *f = AgentFolderOf(_folder);
  const CAgent *agent = f ? f->_agentSpec : NULL;
  const bool backslashes = agent && !agent->Z7Qt_KeepBackslashes
      && !agent->Z7Qt_BackslashNoticeClosed && agent->Z7Qt_HasUnixBackslashes();
  QString text;
  if (backslashes)
    text = UiString(IDS_Z7QT_BACKSLASHES_SHOWN);
  else if (agent && !agent->Z7Qt_WarningNoticeClosed)
    text = ToQ(agent->Z7Qt_GetWarning());
  _noticeText->setText(text);
  _noticeRevert->setVisible(backslashes);
  _notice->setVisible(!text.isEmpty());
}

void Panel::KeepBackslashes()
{
  CAgentFolder *f = AgentFolderOf(_folder);
  if (!f)
    return;
  CAgent *agent = f->_agentSpec;
  // a file opened in another program writes back to an item of the tree
  // being replaced
  for (const CExternalEdit &e : _edits)
  {
    const CAgentFolder *ef = AgentFolderOf(e.FolderOperations);
    if (ef && ef->_agentSpec == agent)
    {
      QMessageBox::information(this, QStringLiteral("7-Zip"),
          UiString(IDS_Z7QT_BACKSLASHES_FILES_OPEN));
      return;
    }
  }
  // the dragged items' indices are of the old tree
  _dragIndices.Clear();
  _dragFolder.Release();
  CAgentFolder *folders[] = { f };
  const HRESULT res = agent->Z7Qt_KeepBackslashesNow(folders, 1);
  _notice->hide();
  RefreshListCtrl();
  LoadFullPathAndShow();
  if (res != S_OK)
    MessageBox_Error_HRESULT(res);
}

Panel::~Panel()
{
  SaveListViewInfo();
  _needSaveInfo = false;
  _model->Clear();
  _destroying = true;
  CloseOpenFolders();
  delete _ui;
}

QAbstractItemView *Panel::CurrentView() const
{
  return _viewMode == 3 ? (QAbstractItemView *)_details : (QAbstractItemView *)_list;
}

void Panel::SetViewMode(int mode)
{
  if (mode < 0 || mode > 3)
    return;
  // keep the focus in this panel if it is here (not with two panels otherwise)
  QWidget *fw = window()->focusWidget();
  const bool hadFocus = fw && isAncestorOf(fw);
  _viewMode = mode;
  if (mode == 3)
    _stack->setCurrentWidget(_details);
  else
  {
    _list->setViewMode(mode == 2 ? QListView::ListMode : QListView::IconMode);
    _list->setFlow(mode == 2 ? QListView::TopToBottom : QListView::LeftToRight);
    _list->setWrapping(true);
    const int s = mode == 0 ? 48 : 16;
    _list->setIconSize(QSize(s, s));
    _list->setGridSize(mode == 0 ? QSize(96, 80) : QSize());
    _list->setSpacing(mode == 1 ? 4 : 0);
    _stack->setCurrentWidget(_list);
  }
  if (hadFocus)
    CurrentView()->setFocus();
}

void Panel::ApplySettings()
{
  CFmSettings st;
  st.Load();
  // selection stays row-based (the panel works on rows); "Full row select"
  // only changes how the focus is drawn
  _details->setAllColumnsShowFocus(st.FullRow);
  _details->setStyleSheet(st.ShowGrid
      ? QStringLiteral("QTreeView::item { border-right: 1px solid palette(midlight); border-bottom: 1px solid palette(midlight); }")
      : QString());
  _singleClick = st.SingleClick;
  const bool changed = st.ShowDots != _showDots;
  _showDots = st.ShowDots;
  if (changed && _folder)
    RefreshListCtrl_SaveFocused();
}

// upstream CPanel::ChangeFlatMode: items of all subfolders in one list
void Panel::SetFlatMode(bool flat)
{
  // like upstream: save the selection before the item list changes
  CSelectedState state;
  SaveSelectedState(state);
  _flatMode = flat;
  if (_folder)
  {
    CMyComPtr<IFolderSetFlatMode> setFlat;
    _folder.QueryInterface(IID_IFolderSetFlatMode, &setFlat);
    if (setFlat)
      setFlat->SetFlatMode(BoolToInt(flat));
  }
  RefreshListCtrl(state);
}

void Panel::FocusAddressBar()
{
  _address->setFocus();
  _address->lineEdit()->selectAll();
}

void Panel::FocusList() { CurrentView()->setFocus(); }

// ---------- folder state ----------

void Panel::SetNewFolder(IFolderFolder *newFolder)
{
  _folder = newFolder;
  _folderOperations.Release();
  if (_folder)
  {
    _folder.QueryInterface(IID_IFolderOperations, &_folderOperations);
    CMyComPtr<IFolderSetFlatMode> setFlat;
    _folder.QueryInterface(IID_IFolderSetFlatMode, &setFlat);
    if (setFlat)
      setFlat->SetFlatMode(BoolToInt(_flatMode));
  }
  _model->SetEditable(_folderOperations != nullptr);
  UpdateNotice();
}

void Panel::ReleaseFolder()
{
  SaveListViewInfo();
  _model->Clear();
  _folderOperations.Release();
  _folder.Release();
}

void Panel::SetToRootFolder()
{
  ReleaseFolder();
  CRootFolder *rootFolderSpec = new CRootFolder;
  SetNewFolder(rootFolderSpec);
  rootFolderSpec->Init();
}

UString Panel::GetFolderTypeID() const
{
  NCOM::CPropVariant prop;
  if (_folder && _folder->GetFolderProperty(kpidType, &prop) == S_OK)
    if (prop.vt == VT_BSTR)
      return (const wchar_t *)prop.bstrVal;
  return UString();
}

bool Panel::IsRootFolder() const { return GetFolderTypeID() == L"RootFolder"; }
bool Panel::IsFSFolder() const { return GetFolderTypeID() == L"FSFolder"; }
bool Panel::IsFSDrivesFolder() const { return GetFolderTypeID() == L"FSDrives"; }

UString Panel::GetFsPath() const
{
  return _currentFolderPrefix;
}

void Panel::LoadFullPath()
{
  _currentFolderPrefix.Empty();
  for (const CFolderLink &folderLink : _parentFolders)
  {
    _currentFolderPrefix += folderLink.ParentFolderPath;
    _currentFolderPrefix += folderLink.RelPath;
    _currentFolderPrefix.Add_PathSepar();
  }
  if (_folder)
    _currentFolderPrefix += GetFolderPath(_folder);
}

void Panel::LoadFullPathAndShow()
{
  LoadFullPath();
  const QString path = ToQ(_currentFolderPrefix);
  AddHistoryItem(path);
  _address->setCurrentIndex(0);
  _address->lineEdit()->setText(path);
  emit FolderChanged(path);
}

// ---------- BindToPath (PanelFolderChange.cpp) ----------

HRESULT Panel::BindToPath(const UString &fullPath, const UString &arcFormat, COpenResult &openRes)
{
  UString path = fullPath;

  openRes.ArchiveIsOpened = false;
  openRes.Encrypted = false;

  for (; !_parentFolders.isEmpty(); CloseOneLevel())
  {
    // ---------- we try to use open archive ----------

    const CFolderLink &link = _parentFolders.back();
    const UString &virtPath = link.VirtualPath;
    if (!path.IsPrefixedBy(virtPath))
      continue;
    UString relatPath = path.Ptr(virtPath.Len());
    if (!relatPath.IsEmpty())
    {
      if (!IS_PATH_SEPAR(relatPath[0]))
        continue;
      else
        relatPath.Delete(0);
    }

    UString relatPath2 = relatPath;
    if (!relatPath2.IsEmpty() && !IS_PATH_SEPAR(relatPath2.Back()))
      relatPath2.Add_PathSepar();

    for (;;)
    {
      const UString foldPath = GetFolderPath(_folder);
      if (relatPath2 == foldPath)
        break;
      if (relatPath.IsPrefixedBy(foldPath))
      {
        path = relatPath.Ptr(foldPath.Len());
        break;
      }
      CMyComPtr<IFolderFolder> newFolder;
      if (_folder->BindToParentFolder(&newFolder) != S_OK || !newFolder)
        return E_FAIL;
      SetNewFolder(newFolder);
    }
    break;
  }

  if (_parentFolders.isEmpty())
  {
    // ---------- we open file or folder from file system ----------

    CloseOpenFolders();
    UString sysPath = path;
    const unsigned prefixSize = NName::GetRootPrefixSize(sysPath);
    if (prefixSize == 0 || sysPath[prefixSize] == 0)
      sysPath.Empty();

    CFileInfo fileInfo;

    while (!sysPath.IsEmpty())
    {
      if (sysPath.Len() <= prefixSize)
      {
        path.DeleteFrom(prefixSize);
        sysPath.Empty();
        break;
      }

      fileInfo.ClearBase();
      if (IsPathSepar(sysPath.Back()))
      {
        CDirEntry fi;
        CEnumerator enumerator;
        enumerator.SetDirPrefix(us2fs(sysPath));
        bool found = false;
        if (enumerator.Next(fi, found))
        {
          fileInfo.SetAsDir();
          fileInfo.Size = 0;
          fileInfo.Name.Empty();
          break;
        }
        sysPath.DeleteBack();
        continue;
      }

      if (fileInfo.Find(us2fs(sysPath)))
        break;
      int pos = sysPath.ReverseFind_PathSepar();
      if (pos < 0)
      {
        sysPath.Empty();
        break;
      }
      {
        if ((unsigned)pos != sysPath.Len() - 1)
          pos++;
        sysPath.DeleteFrom((unsigned)pos);
      }
    }

    SetToRootFolder();

    CMyComPtr<IFolderFolder> newFolder;

    if (sysPath.IsEmpty())
    {
      _folder->BindToFolder(path, &newFolder);
    }
    else if (fileInfo.IsDir())
    {
      NName::NormalizeDirPathPrefix(sysPath);
      _folder->BindToFolder(sysPath, &newFolder);
    }
    else
    {
      FString dirPrefix, fileName;

      NDir::GetFullPathAndSplit(us2fs(sysPath), dirPrefix, fileName);

      HRESULT res = S_OK;
      {
        CTempFileInfo tfi;
        tfi.RelPath = fs2us(fileName);
        tfi.FolderPath = dirPrefix;
        tfi.FilePath = us2fs(sysPath);
        res = OpenAsArc(NULL, tfi, sysPath, arcFormat, openRes);
      }

      if (res == S_FALSE)
        _folder->BindToFolder(fs2us(dirPrefix), &newFolder);
      else
      {
        RINOK(res)
        openRes.ArchiveIsOpened = true;
        _parentFolders.back().ParentFolderPath = fs2us(dirPrefix);
        path.DeleteFrontal(sysPath.Len());
        if (!path.IsEmpty() && IS_PATH_SEPAR(path[0]))
          path.Delete(0);
      }
    }

    if (newFolder)
    {
      SetNewFolder(newFolder);
      return S_OK;
    }
  }

  return BindToNestedPath(path);
}

// The tail of upstream BindToPath(): enter the remaining path components
// inside the open archive. 7zfm-qt addition: a component that is not a
// folder but an item with an in-place stream (a partition, a disk image, a
// tar inside xz, ...) is opened as a nested archive, so typing
// "/x/disk.vhdx/1.linux.img/home" works like navigating there by hand.
HRESULT Panel::BindToNestedPath(UString &path)
{
  unsigned curPos = 0;
  for (; curPos != path.Len();)
  {
    UString s = path.Ptr(curPos);
    const int slashPos = NName::FindSepar(s);
    unsigned skipLen = s.Len();
    if (slashPos >= 0)
    {
      s.DeleteFrom((unsigned)slashPos);
      skipLen = (unsigned)slashPos + 1;
    }
    if (s.IsEmpty())
    {
      curPos += skipLen;
      continue;
    }

    CMyComPtr<IFolderFolder> newFolder;
    _folder->BindToFolder(s, &newFolder);
    if (newFolder)
    {
      curPos += skipLen;
      SetNewFolder(newFolder);
      continue;
    }

    if (_parentFolders.isEmpty())
      break;
    _folder->LoadItems();
    UInt32 numItems = 0;
    _folder->GetNumberOfItems(&numItems);
    UInt32 index = 0;
    for (; index < numItems; index++)
      if (GetItemName(index) == s && !IsItem_Folder(index))
        break;
    if (index == numItems)
      break;
    CMyComPtr<IInArchiveGetStream> getStream;
    _folder.QueryInterface(IID_IInArchiveGetStream, &getStream);
    if (!getStream)
      break;
    CMyComPtr<ISequentialInStream> subSeqStream;
    getStream->GetStream(index, &subSeqStream);
    CMyComPtr<IInStream> subStream;
    if (subSeqStream)
      subSeqStream.QueryInterface(IID_IInStream, &subStream);
    if (!subStream)
    {
      // the tar of a .tar.gz etc. has no in-place stream: it is extracted,
      // as when it is opened by hand
      if (OpenInnerTar())
      {
        curPos += skipLen;
        continue;
      }
      break;
    }
    LoadFullPath();
    CTempFileInfo tfi;
    tfi.FileIndex = index;
    tfi.RelPath = GetItemRelPath(index);
    COpenResult openRes;
    if (OpenAsArc(subStream, tfi, _currentFolderPrefix + tfi.RelPath, UString(), openRes) != S_OK)
      break;
    curPos += skipLen;
  }
  // a path that ends at a .tar.gz etc. shows its tar's contents
  if (curPos == path.Len())
    OpenInnerTar();
  return S_OK;
}

HRESULT Panel::BindToPathAndRefresh(const UString &path)
{
  COpenResult openRes;
  UString s = path;
  if (!s.IsEmpty() && s[0] == '\"' && s.Back() == '\"')
  {
    s.DeleteBack();
    s.Delete(0);
  }
  if (s.IsPrefixedBy(L"~"))
  {
    s.Delete(0);
    s.Insert(0, ToU(QDir::homePath()));
  }
  const HRESULT res = BindToPath(s, UString(), openRes);
  if (res != S_OK && res != E_ABORT && !openRes.ErrorMessage.IsEmpty())
    MessageBox_Error(openRes.ErrorMessage);
  else if (res != S_OK && res != E_ABORT && res != S_FALSE)
    MessageBox_Error_HRESULT(res);
  if (!_folder)
    SetToRootFolder();
  RefreshListCtrl();
  return res;
}

// FM.cpp WM_CREATE: an archive named on the command line that cannot be
// opened (wrong password, not an archive) is reported. Upstream then quits;
// here the panel stays on the archive's folder.
HRESULT Panel::BindToStartPath(const UString &path)
{
  const bool needOpenArc = NFind::DoesFileExist_FollowLink(us2fs(path));
  COpenResult openRes;
  const HRESULT res = BindToPath(path, UString(), openRes);
  if (res != E_ABORT && ((needOpenArc && !openRes.ArchiveIsOpened) || res != S_OK))
  {
    UString m ("Error");
    if (res == S_FALSE || res == S_OK)
      m = MyFormatNew(openRes.Encrypted ?
            IDS_CANT_OPEN_ENCRYPTED_ARCHIVE :
            IDS_CANT_OPEN_ARCHIVE,
          path);
    else
      m = HResultToMessage(res);
    if (!openRes.ErrorMessage.IsEmpty())
    {
      m.Add_LF();
      m += openRes.ErrorMessage;
    }
    MessageBox_Error(m);
  }
  if (!_folder)
    SetToRootFolder();
  RefreshListCtrl();
  return res;
}

void Panel::OpenParentFolder()
{
  LoadFullPath();

  UString parentFolderPrefix;
  UString focusedName;

  if (!_currentFolderPrefix.IsEmpty())
  {
    const wchar_t c = _currentFolderPrefix.Back();
    if (IS_PATH_SEPAR(c))
    {
      focusedName = _currentFolderPrefix;
      focusedName.DeleteBack();
      const int pos = focusedName.ReverseFind_PathSepar();
      if (pos >= 0)
      {
        parentFolderPrefix = focusedName;
        parentFolderPrefix.DeleteFrom((unsigned)(pos + 1));
        focusedName.DeleteFrontal((unsigned)(pos + 1));
      }
      if (focusedName.IsEmpty() && _currentFolderPrefix == L"/")
        focusedName = L"/";
    }
  }

  CMyComPtr<IFolderFolder> newFolder;
  _folder->BindToParentFolder(&newFolder);

  if (newFolder)
    SetNewFolder(newFolder);
  else
  {
    bool needSetFolder = true;
    if (!_parentFolders.isEmpty())
    {
      bool innerTar;
      {
        const CFolderLink &link = _parentFolders.back();
        parentFolderPrefix = link.ParentFolderPath;
        focusedName = link.RelPath;
        innerTar = link.InnerTar;
      }
      CloseOneLevel();
      // 7zfm-qt: the .tar.gz etc. was never shown with its single .tar:
      // leave it too
      if (innerTar && !_parentFolders.isEmpty())
      {
        {
          const CFolderLink &link = _parentFolders.back();
          parentFolderPrefix = link.ParentFolderPath;
          focusedName = link.RelPath;
        }
        CloseOneLevel();
      }
      needSetFolder = (!_folder);
    }

    if (needSetFolder)
    {
      COpenResult openRes;
      BindToPath(parentFolderPrefix, UString(), openRes);
    }
  }

  CSelectedState state;
  state.FocusedName = focusedName;
  state.FocusedName_Defined = true;
  LoadFullPath();
  RefreshListCtrl(state);
}

void Panel::CloseOneLevel()
{
  ReleaseFolder();
  {
    CFolderLink &link = _parentFolders.back();
    if (link.ParentFolder)
      SetNewFolder(link.ParentFolder);
    AskWriteBack(link);
  }
  _parentFolders.removeLast();
}

// upstream OpenParentArchiveFolder(): a nested archive that was extracted to
// a temp file and changed there (items added, deleted, renamed) is offered
// back to the archive it came from. Upstream asks only on Up; here leaving
// it any way asks, except when the panel goes away.
void Panel::AskWriteBack(const CFolderLink &link)
{
  if (_destroying || link.IsVirtual || !link.NeedDelete || !link.ParentFolder
      || link.FileIndex == (UInt32)(Int32)-1)
    return;
  NFind::CFileInfo newFileInfo;
  if (!newFileInfo.Find(link.FilePath))
    return;
  if (newFileInfo.Size == link.FileInfo.Size
      && Compare_FiTime(&newFileInfo.MTime, &link.FileInfo.MTime) == 0)
    return;
  const UString message = MyFormatNew(IDS_WANT_UPDATE_MODIFIED_FILE, link.RelPath);
  if (QMessageBox::question(this, QStringLiteral("7-Zip"), ToQ(message),
      QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
    return;
  CMyComPtr<IFolderOperations> ops;
  link.ParentFolder.QueryInterface(IID_IFolderOperations, &ops);
  if (!ops)
  {
    MessageBox_Error(LangString(IDS_OPERATION_IS_NOT_SUPPORTED));
    return;
  }
  // the parent archive's password: the level below this one
  CFolderOpPassword pw;
  if (_parentFolders.size() >= 2)
  {
    const CFolderLink &parent = _parentFolders[_parentFolders.size() - 2];
    pw.UsePassword = parent.UsePassword;
    pw.Password = parent.Password;
  }
  const HRESULT res = FolderOp_CopyFromFile(ops, link.FileIndex,
      fs2us(link.FilePath), link.RelPath, pw);
  if (res != S_OK && res != E_ABORT)
    MessageBox_Error(HResultToMessage(res));
}

// 7zfm-qt: a .tar.gz (.tar.bz2, .tar.xz, .tar.zst, .tar.Z, .tar.lzma, .tar.lz,
// .tar.lz4) holds one .tar; its contents are shown right away, by opening that tar as a
// double-click would. Up leaves both together (OpenParentFolder).
bool Panel::OpenInnerTar()
{
  if (_parentFolders.isEmpty() || !_folder)
    return false;
  {
    NCOM::CPropVariant prop;
    if (_folder->GetFolderProperty(kpidType, &prop) != S_OK || prop.vt != VT_BSTR)
      return false;
    const UString type = prop.bstrVal;
    static const char * const kCompressors[] =
      { "7-Zip.gzip", "7-Zip.bzip2", "7-Zip.xz", "7-Zip.zstd", "7-Zip.Z", "7-Zip.lzma", "7-Zip.lzip",
        "7-Zip.lz4" };
    bool isCompressor = false;
    for (const char *c : kCompressors)
      if (type.IsEqualTo_Ascii_NoCase(c))
        isCompressor = true;
    if (!isCompressor)
      return false;
  }
  // the archive's root, with its single item
  if (!GetFolderPath(_folder).IsEmpty())
    return false;
  _folder->LoadItems();
  UInt32 numItems = 0;
  if (_folder->GetNumberOfItems(&numItems) != S_OK || numItems != 1 || IsItem_Folder(0))
    return false;
  const UString name = GetItemName(0);
  if (name.Len() <= 4 || !StringsAreEqualNoCase_Ascii(name.RightPtr(4), ".tar"))
    return false;

  LoadFullPath();
  const int depth = _parentFolders.size();
  _quietOpenErrors = true;
  // not in place, even when the decompressor can seek (a multi-block xz):
  // opening a tar reads its headers through the whole stream anyway, and
  // seeking decodes on one thread. Extracting decodes the blocks on all
  // cores (5x faster on 16), shows its progress at once, and the tar's
  // files then read without decoding again.
  _extractNested = true;
  OpenItemInArchive(0, true, false, false, false, L"tar");
  _extractNested = false;
  _quietOpenErrors = false;
  if (_parentFolders.size() != depth + 1)
    return false;
  _parentFolders.back().InnerTar = true;
  return true;
}

void Panel::CloseOpenFolders()
{
  while (!_parentFolders.isEmpty())
    CloseOneLevel();
  ReleaseFolder();
}

void Panel::OpenRootFolder()
{
  CloseOpenFolders();
  SetToRootFolder();
  RefreshListCtrl();
}

// ---------- opening archives (PanelItemOpen.cpp) ----------

HRESULT Panel::OpenAsArc(IInStream *inStream,
    const CTempFileInfo &tempFileInfo,
    const UString &virtualFilePath,
    const UString &arcFormat,
    COpenResult &openRes)
{
  openRes.Encrypted = false;
  CFolderLink folderLink;
  (CTempFileInfo &)folderLink = tempFileInfo;

  if (inStream)
    folderLink.IsVirtual = true;
  else
  {
    if (!folderLink.FileInfo.Find(folderLink.FilePath))
      return GetLastError_noZero_HRESULT();
    if (folderLink.FileInfo.IsDir())
      return S_FALSE;
    folderLink.IsVirtual = false;
  }

  folderLink.VirtualPath = virtualFilePath;

  CFfpOpen ffp;
  const HRESULT res = ffp.OpenFileFolderPlugin(inStream,
      folderLink.FilePath.IsEmpty() ? us2fs(virtualFilePath) : folderLink.FilePath,
      arcFormat, _ui);

  openRes.Encrypted = ffp.Encrypted;
  openRes.ErrorMessage = ffp.ErrorMessage;

  RINOK(res)

  folderLink.Password = ffp.Password;
  folderLink.UsePassword = ffp.Encrypted;

  if (_folder)
    folderLink.ParentFolderPath = GetFolderPath(_folder);
  else
    folderLink.ParentFolderPath = _currentFolderPrefix;

  if (!_parentFolders.isEmpty())
    folderLink.ParentFolder = _folder;

  _parentFolders.append(folderLink);

  ReleaseFolder();
  SetNewFolder(ffp.Folder);

  if (!openRes.ErrorMessage.IsEmpty())
    MessageBox_Error(openRes.ErrorMessage);

  return S_OK;
}

HRESULT Panel::OpenAsArc_Msg(IInStream *inStream,
    const CTempFileInfo &tempFileInfo,
    const UString &virtualFilePath,
    const UString &arcFormat)
{
  COpenResult opRes;

  HRESULT res = OpenAsArc(inStream, tempFileInfo, virtualFilePath, arcFormat, opRes);

  if (res == S_OK)
    return res;
  if (res == E_ABORT)
    return res;
  if (res == S_FALSE && _quietOpenErrors && !opRes.Encrypted)
    return res;

  if (opRes.Encrypted || res != S_FALSE)
  {
    UString message;
    if (res == S_FALSE)
    {
      message = MyFormatNew(
          opRes.Encrypted ?
            IDS_CANT_OPEN_ENCRYPTED_ARCHIVE :
            IDS_CANT_OPEN_ARCHIVE,
          virtualFilePath);
    }
    else
      message = HResultToMessage(res);
    MessageBox_Error(message);
  }

  return res;
}

HRESULT Panel::OpenAsArc_Name(const UString &relPath, const UString &arcFormat)
{
  CTempFileInfo tfi;
  tfi.RelPath = relPath;
  tfi.FolderPath = us2fs(GetFsPath());
  const UString fullPath = GetFsPath() + relPath;
  tfi.FilePath = us2fs(fullPath);
  return OpenAsArc_Msg(NULL, tfi, fullPath, arcFormat);
}

HRESULT Panel::OpenAsArc_Index(unsigned index, const wchar_t *type)
{
  HRESULT res = OpenAsArc_Name(GetItemRelPath(index), type ? type : L"");
  if (res != S_OK)
    return res;
  RefreshListCtrl();
  return S_OK;
}

void Panel::OpenItem(unsigned index, bool tryInternal, bool tryExternal, const wchar_t *type)
{
  const UString name = GetItemRelPath(index);

  if (!_parentFolders.isEmpty())
  {
    OpenItemInArchive(index, tryInternal, tryExternal, false, false, type);
    return;
  }

  UString prefix = GetFsPath();
  UString fullPath = prefix + name;

  if (tryInternal)
  {
    HRESULT res = OpenAsArc_Index(index, type);
    if (res == S_OK)
    {
      if (OpenInnerTar())
        LoadFullPathAndShow();
      return;
    }
    // 7zfm-qt: OpenAsArc_Msg has shown the error already (upstream shows
    // it a second time here since its 17.01 change there), so only return
    if (res != S_FALSE)
      return;
  }

  if (tryExternal)
    StartApplication(fullPath, false, false);
}

void Panel::OpenFocusedItemOutside()
{
  const int focused = FocusedRealIndex();
  if (focused < 0 || IsItem_Folder((unsigned)focused))
    return;
  if (_parentFolders.isEmpty())
    StartApplication(GetFsPath() + GetItemRelPath((unsigned)focused), false, false);
  else
    OpenItemInArchive((unsigned)focused, false, true, false, false, NULL);
}

void Panel::EditItem(bool useEditor)
{
  const int focused = FocusedRealIndex();
  if (focused < 0 || IsItem_Folder((unsigned)focused))
    return;
  if (_parentFolders.isEmpty())
    StartApplication(GetFsPath() + GetItemRelPath((unsigned)focused), true, useEditor);
  else
    OpenItemInArchive((unsigned)focused, false, true, true, useEditor, NULL);
}

std::shared_ptr<QTemporaryDir> Panel::CreateTempDir()
{
  // upstream uses %TEMP%\7zO*; we avoid tmpfs /tmp (RAM) for big items
  QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
  QDir().mkpath(base);
  auto dir = std::make_shared<QTemporaryDir>(base + QLatin1String("/7zO"));
  if (!dir->isValid())
    return nullptr;
  return dir;
}

bool Panel::StartApplication(const UString &path, bool editMode, bool useEditor)
{
  const QString file = ToQ(path);
  if (editMode)
  {
    // upstream: F3 uses the configured Viewer, F4 the Editor (Options > Editor)
    UString command;
    ReadRegEditor(useEditor, command);
    if (!command.IsEmpty())
    {
      if (DesktopLaunch::RunCommand(ToQ(command), file))
        return true;
      MessageBox_Error(LangString(IDS_CANNOT_START_EDITOR));
      return false;
    }
    // upstream falls back to notepad.exe for both; here F4 opens the
    // desktop's text editor and F3 (View) the file's default application
    if (useEditor)
      return DesktopLaunch::OpenInTextEditor(file);
  }
  return DesktopLaunch::OpenWithDefaultApp(file);
}

void Panel::OpenItemInArchive(unsigned index, bool tryInternal, bool tryExternal,
    bool editMode, bool useEditor, const wchar_t *type)
{
  const UString name = GetItemName(index);
  const UString relPath = GetItemRelPath(index);

  if (!_folderOperations)
  {
    MessageBox_Error(LangString(IDS_OPERATION_IS_NOT_SUPPORTED));
    return;
  }

  bool tryAsArchive = tryInternal;

  const UString fullVirtPath = _currentFolderPrefix + relPath;

  std::shared_ptr<QTemporaryDir> tempDirectory = CreateTempDir();
  if (!tempDirectory)
  {
    MessageBox_Error(LangString(IDS_Z7QT_CANNOT_CREATE_TEMP));
    return;
  }

  FString tempDir = QToFs(tempDirectory->path());
  FString tempDirNorm = tempDir;
  NName::NormalizeDirPathPrefix(tempDirNorm);
  const FString tempFilePath = tempDirNorm + us2fs(Get_Correct_FsFile_Name(name));

  CTempFileInfo tempFileInfo;
  tempFileInfo.FileIndex = index;
  tempFileInfo.RelPath = relPath;
  tempFileInfo.FolderPath = tempDir;
  tempFileInfo.FilePath = tempFilePath;
  tempFileInfo.NeedDelete = true;

  if (tryAsArchive && !_extractNested)
  {
    CMyComPtr<IInArchiveGetStream> getStream;
    _folder.QueryInterface(IID_IInArchiveGetStream, &getStream);
    if (getStream)
    {
      CMyComPtr<ISequentialInStream> subSeqStream;
      getStream->GetStream(index, &subSeqStream);
      if (subSeqStream)
      {
        CMyComPtr<IInStream> subStream;
        subSeqStream.QueryInterface(IID_IInStream, &subStream);
        if (subStream)
        {
          // the nested item is opened in place: nothing is extracted
          CTempFileInfo tfi = tempFileInfo;
          tfi.FolderPath.Empty();
          tfi.FilePath.Empty();
          tfi.NeedDelete = false;
          HRESULT res = OpenAsArc_Msg(subStream, tfi, fullVirtPath, type ? type : L"");
          if (res == S_OK)
          {
            RefreshListCtrl();
            OpenInnerTar();
            return;
          }
          if (res == E_ABORT || res != S_FALSE)
            return;
          if (!tryExternal)
            return;
          tryAsArchive = false;
        }
      }
    }
  }

  CRecordVector<UInt32> indices;
  indices.Add(index);

  UStringVector messages;

  bool usePassword = false;
  UString password;
  if (!_parentFolders.isEmpty())
  {
    const CFolderLink &fl = _parentFolders.back();
    usePassword = fl.UsePassword;
    password = fl.Password;
  }

  CVirtFileSystem *virtFileSystemSpec = NULL;
  CMyComPtr<ISequentialOutStream> virtFileSystem;

  CCopyToOptions options;
  options.includeAltStreams = true;
  options.replaceAltStreamChars = false;

  if (tryAsArchive)
  {
    NCOM::CPropVariant prop;
    _folder->GetProperty(index, kpidSize, &prop);
    size_t ramSize = (size_t)1 << 30;
    const bool ramDefined = NSystem::GetRamSize(ramSize);
    const size_t fileLimit = ramDefined ?
        ramSize >> MyMax((unsigned)_parentFolders.size() + 1, 8u) :
        (size_t)1 << 22;
    UInt64 fileSize = 0;
    if (!ConvertPropVariantToUInt64(prop, fileSize))
      fileSize = fileLimit;

    if (fileSize <= fileLimit)
    {
      // small item: extract into RAM and open it from there
      options.streamMode = true;
      virtFileSystemSpec = new CVirtFileSystem;
      virtFileSystem = virtFileSystemSpec;
      virtFileSystemSpec->FileName = name;
      virtFileSystemSpec->IsAltStreamFile = false;
      virtFileSystemSpec->MaxTotalAllocSize = (size_t)fileSize + (1 << 16);
      virtFileSystemSpec->DirPrefix = tempDirNorm;
      options.VirtFileSystemSpec = virtFileSystemSpec;
    }
  }

  options.folder = fs2us(tempDirNorm);
  options.showErrorMessages = true;

  const HRESULT result = CopyTo(options, indices, &messages, usePassword, password);

  if (!_parentFolders.isEmpty())
  {
    CFolderLink &fl = _parentFolders.back();
    fl.UsePassword = usePassword;
    fl.Password = password;
  }

  if (!messages.IsEmpty())
    return;
  if (result != S_OK)
  {
    if (result != E_ABORT)
      MessageBox_Error_HRESULT(result);
    return;
  }

  if (virtFileSystemSpec && !virtFileSystemSpec->WasStreamFlushedToFS())
  {
    int index_in_Files = virtFileSystemSpec->Index_of_MainExtractedFile_in_Files;
    if (index_in_Files < 0)
    {
      if (virtFileSystemSpec->Files.Size() != 1)
      {
        MessageBox_Error_HRESULT(E_FAIL);
        return;
      }
      index_in_Files = 0;
    }
    {
      const CVirtFile &file = virtFileSystemSpec->Files[(unsigned)index_in_Files];
      CMyComPtr2_Create<IInStream, CBufInStream> bufInStream;
      bufInStream->Init(file.Data, file.WrittenSize, virtFileSystem);
      CTempFileInfo tfi = tempFileInfo;
      tfi.FilePath.Empty();
      tfi.NeedDelete = false;
      const HRESULT res = OpenAsArc_Msg(bufInStream, tfi, fullVirtPath, type ? type : L"");
      if (res == S_OK)
      {
        RefreshListCtrl();
        OpenInnerTar();
        return;
      }
      if (res == E_ABORT || res != S_FALSE)
        return;
      if (!tryExternal)
        return;
      tryAsArchive = false;
      const HRESULT flushRes = virtFileSystemSpec->FlushToDisk(true);
      if (flushRes != S_OK)
      {
        MessageBox_Error_HRESULT(flushRes); // 7zfm-qt: upstream says nothing
        return;
      }
    }
  }

  if (tryAsArchive)
  {
    const HRESULT res = OpenAsArc_Msg(NULL, tempFileInfo, fullVirtPath, type ? type : L"");
    if (res == S_OK)
    {
      _parentFolders.back().TempDir = tempDirectory;  // keep it while open
      RefreshListCtrl();
      OpenInnerTar();
      return;
    }
    if (res == E_ABORT || res != S_FALSE)
      return;
  }

  if (!tryExternal)
    return;

  NFind::CFileInfo fi;
  if (!fi.Find(tempFilePath))
    return;
  // upstream watches the started process and offers to write back changes
  // (phase 3); the temp copy is kept until 7zfm-qt exits
  if (StartApplication(fs2us(tempFilePath), editMode, useEditor))
  {
    _externalTemps.append(tempDirectory);
    if (_folderOperations)
    {
      CExternalEdit e;
      e.TempDir = tempDirectory;
      e.FilePath = FsToQ(tempFilePath);
      e.Index = index;
      e.FolderOperations = _folderOperations;
      e.RelPath = relPath;
      e.FullVirtPath = fullVirtPath;
      e.UsePassword = usePassword;
      e.Password = password;
      const QFileInfo fi(e.FilePath);
      e.Size = fi.size();
      e.MTimeMs = fi.lastModified().toMSecsSinceEpoch();
      WatchExternalEdit(e);
    }
  }
}

void Panel::OpenFolder(unsigned index)
{
  CMyComPtr<IFolderFolder> newFolder;
  const HRESULT res = _folder->BindToFolder(index, &newFolder);
  if (res != S_OK)
  {
    MessageBox_Error_HRESULT(res);
    return;
  }
  if (!newFolder)
    return;
  SetNewFolder(newFolder);
  LoadFullPath();
  RefreshListCtrl();
}

// ---------- items (PanelItems.cpp) ----------

UString Panel::GetItemName(unsigned realIndex) const
{
  NCOM::CPropVariant prop;
  if (_folder->GetProperty(realIndex, kpidName, &prop) != S_OK)
    return UString();
  if (prop.vt != VT_BSTR)
    return UString();
  return prop.bstrVal;
}

UString Panel::GetItemRelPath(unsigned realIndex) const
{
  UString s;
  NCOM::CPropVariant prop;
  if (_folder->GetProperty(realIndex, kpidPrefix, &prop) == S_OK && prop.vt == VT_BSTR)
    s = prop.bstrVal;
  s += GetItemName(realIndex);
  return s;
}

bool Panel::IsItem_Folder(unsigned realIndex) const
{
  NCOM::CPropVariant prop;
  if (_folder->GetProperty(realIndex, kpidIsDir, &prop) != S_OK)
    return false;
  return prop.vt == VT_BOOL && prop.boolVal != VARIANT_FALSE;
}

UInt64 Panel::GetItemSize(unsigned realIndex) const
{
  NCOM::CPropVariant prop;
  if (_folder->GetProperty(realIndex, kpidSize, &prop) != S_OK)
    return 0;
  UInt64 v = 0;
  ConvertPropVariantToUInt64(prop, v);
  return v;
}

int Panel::FocusedRealIndex() const
{
  const QModelIndex cur = _selection->currentIndex();
  if (!cur.isValid())
    return -1;
  return (int)_model->RealIndex(cur.row());
}

void Panel::Get_ItemIndices_Operated(CRecordVector<UInt32> &indices) const
{
  indices.Clear();
  const QModelIndexList rows = _selection->selectedRows();
  for (const QModelIndex &i : rows)
    if (!_model->IsParentRow(i.row()))
      indices.Add(_model->RealIndex(i.row()));
  if (indices.IsEmpty())
  {
    const int focused = FocusedRealIndex();
    if (focused >= 0)
      indices.Add((UInt32)focused);
  }
  indices.Sort([](const UInt32 *a, const UInt32 *b, void *) { return MyCompare(*a, *b); }, NULL);
}

void Panel::OpenSelectedItems(bool tryInternal)
{
  CRecordVector<UInt32> indices;
  Get_ItemIndices_Operated(indices);
  // the ".." item, with nothing selected, goes up (upstream OnItemActivated)
  if (indices.IsEmpty() && _model->IsParentRow(_selection->currentIndex().row()))
  {
    OpenParentFolder();
    return;
  }
  if (indices.Size() > 20)
  {
    MessageBox_Error(LangString(IDS_TOO_MANY_ITEMS));
    return;
  }

  bool dirIsStarted = false;
  FOR_VECTOR (i, indices)
  {
    const UInt32 index = indices[i];
    if (IsItem_Folder(index))
    {
      if (!dirIsStarted)
      {
        if (tryInternal)
        {
          OpenFolder(index);
          // dirIsStarted = true;
          break;
        }
        else if (IsFSFolder())
          dirIsStarted = true;
      }
    }
    else
      OpenItem(index, (tryInternal && indices.Size() == 1), true);
  }
}

void Panel::OpenFocusedItemAsInternal(const wchar_t *type)
{
  const int focusedItem = FocusedRealIndex();
  if (focusedItem < 0)
    return;
  const UInt32 realIndex = (UInt32)focusedItem;
  if (IsItem_Folder(realIndex))
    OpenFolder(realIndex);
  else
    OpenItem(realIndex, true, false, type);
}

void Panel::OnActivated()
{
  OpenSelectedItems(true);
}

void Panel::OnAddressEntered()
{
  BindToPathAndRefresh(ToU(_address->lineEdit()->text()));
  FocusList();
}

// ---------- refresh ----------

void Panel::SaveSelectedState(CSelectedState &s) const
{
  s.FocusedName_Defined = false;
  s.FocusedName.Empty();
  s.SelectedNames.Clear();
  const QModelIndex cur = _selection->currentIndex();
  if (cur.isValid())
  {
    s.FocusedItem = cur.row();
    s.FocusedName = _model->ItemName(cur.row());
    s.FocusedName_Defined = true;
  }
  for (const QModelIndex &i : _selection->selectedRows())
    if (!_model->IsParentRow(i.row()))
      s.SelectedNames.Add(_model->ItemName(i.row()));
}

void Panel::RefreshListCtrl()
{
  RefreshListCtrl(CSelectedState());
}

void Panel::RefreshListCtrl_SaveFocused()
{
  CSelectedState state;
  SaveSelectedState(state);
  RefreshListCtrl(state);
}

void Panel::RefreshListCtrl(const CSelectedState &state)
{
  if (!_folder)
    return;
  SaveListViewInfo();
  const HRESULT res = _folder->LoadItems();
  if (res != S_OK)
    MessageBox_Error_HRESULT(res);
  // as upstream: no ".." in the root folder (the drives)
  _model->SetFolder(_folder, _showDots && !IsRootFolder());
  InitColumns();
  const int nCols = _model->columnCount();

  QItemSelection sel;
  FOR_VECTOR (i, state.SelectedNames)
  {
    const int row = _model->RowOfName(state.SelectedNames[i]);
    if (row >= 0)
      sel.select(_model->index(row, 0), _model->index(row, nCols - 1));
  }
  int focusRow = -1;
  if (state.FocusedName_Defined)
    focusRow = _model->RowOfName(state.FocusedName);
  if (focusRow < 0 && state.FocusedItem >= 0)
    focusRow = qMin(state.FocusedItem, _model->rowCount() - 1);
  if (focusRow < 0 && _model->rowCount() > 0)
    focusRow = 0;
  if (focusRow >= 0)
  {
    _selection->setCurrentIndex(_model->index(focusRow, 0), QItemSelectionModel::NoUpdate);
    if (sel.isEmpty() && state.SelectFocused && state.FocusedName_Defined)
      sel.select(_model->index(focusRow, 0), _model->index(focusRow, nCols - 1));
    CurrentView()->scrollTo(_model->index(focusRow, 0));
  }
  _selection->select(sel, QItemSelectionModel::ClearAndSelect);

  LoadFullPathAndShow();
  emit StatusChanged();
}

// ---------- columns (PanelItems.cpp InitColumns / SaveListViewInfo) ----------

static bool GetColumnVisible(PROPID propID, bool isFsFolder)
{
  if (isFsFolder)
  {
    switch (propID)
    {
      case kpidATime:
      case kpidChangeTime:
      case kpidAttrib:
      case kpidPackSize:
      case kpidINode:
      case kpidLinks:
      case kpidNtReparse:
        return false;
    }
  }
  return true;
}

static unsigned GetColumnWidth(PROPID propID)
{
  switch (propID)
  {
    case kpidName: return 300;  // upstream 160 at 96 dpi with a smaller font
    case kpidMTime: case kpidCTime: case kpidATime: case kpidChangeTime: return 135;
    case kpidSize: case kpidPackSize: case kpidTotalSize: case kpidFreeSpace: return 130;
  }
  return 100;
}

void Panel::InitColumns()
{
  const UString oldType = _typeIDString;
  _typeIDString = GetFolderTypeID();
  if (!_needSaveInfo || _typeIDString != oldType)
    _listViewInfo.Read(_typeIDString);

  QHeaderView *h = _details->header();
  const QVector<FolderModel::CColumn> &cols = _model->Columns();
  const bool isFsFolder = IsFSFolder();

  // defaults, then saved layout (order of saved visible columns first)
  QVector<int> order;
  QVector<bool> visible(cols.size());
  QVector<int> width(cols.size());
  for (int c = 0; c < cols.size(); c++)
  {
    visible[c] = GetColumnVisible(cols[c].ID, isFsFolder);
    width[c] = (int)GetColumnWidth(cols[c].ID);
    // disk models and LVM names; "Block devices (raw disks)"
    if (cols[c].ID == kpidType)
      width[c] = IsFSDrivesFolder() ? 270 : IsRootFolder() ? 160 : width[c];
  }
  QVector<bool> placed(cols.size(), false);
  FOR_VECTOR (i, _listViewInfo.Columns)
  {
    const CColumnInfo &ci = _listViewInfo.Columns[i];
    const int c = _model->ColumnOfPropID(ci.PropID);
    if (c < 0 || placed[c])
      continue;
    placed[c] = true;
    visible[c] = ci.IsVisible || ci.PropID == kpidName;
    if (ci.Width > 0)
      width[c] = (int)ci.Width;
    order.append(c);
  }
  for (int c = 0; c < cols.size(); c++)
    if (!placed[c])
    {
      // a Path column (flat view) not in the saved layout goes after Name
      if (cols[c].ID == kpidPrefix && !order.isEmpty())
        order.insert(1, c);
      else
        order.append(c);
    }

  for (int vis = 0; vis < order.size(); vis++)
  {
    const int logical = order[vis];
    const int curVisual = h->visualIndex(logical);
    if (curVisual != vis)
      h->moveSection(curVisual, vis);
    h->setSectionHidden(logical, !visible[logical]);
    h->resizeSection(logical, width[logical]);
  }

  if (_listViewInfo.IsLoaded && _model->ColumnOfPropID(_listViewInfo.SortID) >= 0
      && (_listViewInfo.SortID != _model->SortPropID() || _listViewInfo.Ascending != _model->SortAscending()))
    _model->SortByPropID(_listViewInfo.SortID, _listViewInfo.Ascending);
  h->setSortIndicator(_model->SortColumn(), _model->SortAscending() ? Qt::AscendingOrder : Qt::DescendingOrder);
  _needSaveInfo = true;
}

void Panel::SaveListViewInfo()
{
  if (!_needSaveInfo)
    return;
  QHeaderView *h = _details->header();
  const QVector<FolderModel::CColumn> &cols = _model->Columns();
  if (cols.isEmpty())
    return;

  CListViewInfo viewInfo;
  // visible columns in display order, then hidden ones (as upstream)
  for (int pass = 0; pass < 2; pass++)
    for (int vis = 0; vis < h->count(); vis++)
    {
      const int logical = h->logicalIndex(vis);
      if (logical < 0 || logical >= cols.size())
        continue;
      const bool hidden = h->isSectionHidden(logical);
      if (hidden != (pass == 1))
        continue;
      CColumnInfo ci;
      ci.PropID = cols[logical].ID;
      ci.IsVisible = !hidden;
      ci.Width = (UInt32)(hidden ? (int)GetColumnWidth(ci.PropID) : h->sectionSize(logical));
      viewInfo.Columns.Add(ci);
    }
  viewInfo.SortID = _model->SortPropID();
  viewInfo.Ascending = _model->SortAscending();
  viewInfo.IsLoaded = true;
  if (!_listViewInfo.IsEqual(viewInfo))
  {
    viewInfo.Save(_typeIDString);
    _listViewInfo = viewInfo;
  }
}

void Panel::ShowHeaderMenu(const QPoint &pos)
{
  QHeaderView *h = _details->header();
  QMenu menu(this);
  const QVector<FolderModel::CColumn> &cols = _model->Columns();
  for (int c = 0; c < cols.size(); c++)
  {
    QAction *a = menu.addAction(cols[c].Name);
    a->setCheckable(true);
    a->setChecked(!h->isSectionHidden(c));
    a->setEnabled(cols[c].ID != kpidName);
    connect(a, &QAction::toggled, this, [this, h, c](bool on) {
      h->setSectionHidden(c, !on);
      if (on && h->sectionSize(c) < 20)
        h->resizeSection(c, 100);
      SaveListViewInfo();
    });
  }
  menu.exec(h->mapToGlobal(pos));
}

QStringList Panel::History() const
{
  QStringList l;
  for (int i = 0; i < _address->count(); i++)
    l << _address->itemText(i);
  return l;
}

void Panel::AddHistoryItem(const QString &path)
{
  // folder history (upstream AppState FolderHistory, shared by both panels)
  const QString cur = _address->lineEdit()->text();
  const int old = _address->findText(path);
  if (old >= 0)
    _address->removeItem(old);
  _address->insertItem(0, path);
  while (_address->count() > 50)
    _address->removeItem(_address->count() - 1);
  _address->lineEdit()->setText(cur);
}

void Panel::SetHistory(const QStringList &paths)
{
  const QString cur = _address->lineEdit()->text();
  _address->clear();
  _address->addItems(paths);
  _address->lineEdit()->setText(cur);
}

// ---------- selection (PanelSelect.cpp) ----------

void Panel::SelectAll(bool select)
{
  if (select)
  {
    CurrentView()->selectAll();
    if (_model->NumParentRows() != 0)
      _selection->select(_model->index(0, 0), QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
  }
  else
    _selection->clearSelection();
}

void Panel::InvertSelection()
{
  const int n = _model->rowCount();
  const int first = _model->NumParentRows();
  if (n <= first)
    return;
  QItemSelection all(_model->index(first, 0), _model->index(n - 1, _model->columnCount() - 1));
  _selection->select(all, QItemSelectionModel::Toggle | QItemSelectionModel::Rows);
}

void Panel::SelectByMask(bool select)
{
  bool ok = false;
  const QString mask = QInputDialog::getText(this,
      ToQ(LangString(select ? IDS_SELECT : IDS_DESELECT)),
      ToQ(LangString(IDS_SELECT_MASK)), QLineEdit::Normal, QStringLiteral("*"), &ok);
  if (!ok || mask.isEmpty())
    return;
  const UString m = ToU(mask);
  QItemSelection sel;
  const int nCols = _model->columnCount();
  for (int row = _model->NumParentRows(); row < _model->rowCount(); row++)
    if (DoesWildcardMatchName(m, _model->ItemName(row)))
      sel.select(_model->index(row, 0), _model->index(row, nCols - 1));
  _selection->select(sel, (select ? QItemSelectionModel::Select : QItemSelectionModel::Deselect));
}

void Panel::SelectByName(const QString &name)
{
  const int row = _model->RowOfName(ToU(name));
  if (row < 0)
    return;
  const QModelIndex i = _model->index(row, 0);
  _selection->setCurrentIndex(i, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  CurrentView()->scrollTo(i);
}

// ---------- drag out (upstream PanelDrag.cpp) ----------

// The drag's data. The URLs of items in an archive point into a temp folder
// that is filled only when a drop asks for them (Panel::DragFileData).
class DragMimeData : public QMimeData
{
public:
  DragMimeData(Panel *panel, const QStringList &lazyFormats):
      _panel(panel), _lazy(lazyFormats) {}
  QStringList formats() const override
  {
    QStringList f = _lazy;
    for (const QString &s : QMimeData::formats())
      if (!f.contains(s))
        f << s;
    return f;
  }
  bool hasFormat(const QString &format) const override
  {
    return _lazy.contains(format) || QMimeData::hasFormat(format);
  }
protected:
  QVariant retrieveData(const QString &format, QMetaType type) const override
  {
    // Qt (6.12) offers this for the URLs by itself, and asks for them next
    if (_panel && format == QLatin1String("application/vnd.portal.filetransfer"))
      _panel->DragPortalRequested();
    if (_lazy.contains(format))
      return _panel ? _panel->DragFileData(format) : QVariant();
    return QMimeData::retrieveData(format, type);
  }
private:
  QPointer<Panel> _panel;
  QStringList _lazy;
};

QMimeData *Panel::CreateDragData()
{
  CRecordVector<UInt32> indices;
  Get_ItemIndices_Operated(indices);
  if (indices.IsEmpty())
    return nullptr;

  QList<QUrl> urls;
  if (_parentFolders.isEmpty() && IsFSFolder())
  {
    FOR_VECTOR (i, indices)
      urls << QUrl::fromLocalFile(ToQ(GetFsPath() + GetItemRelPath(indices[i])));
    auto *mime = new QMimeData;
    mime->setUrls(urls);
    // GNOME/KDE file managers understand this for copy vs. move
    mime->setData(QStringLiteral("x-special/gnome-copied-files"),
        QByteArray("copy\n") + QUrl::toStringList(urls, QUrl::FullyEncoded).join(QLatin1Char('\n')).toUtf8());
    return mime;
  }

  // Like 7zFM, nothing is extracted yet: only where the items will go.
  std::shared_ptr<QTemporaryDir> temp = CreateTempDir();
  if (!temp)
    return nullptr;
  UString dir = ToU(temp->path());
  NName::NormalizeDirPathPrefix(dir);
  // as upstream: "." and ".." (a crafted archive's folder names) become "_",
  // or the URL would name the temp folder's parent
  FOR_VECTOR (i, indices)
    urls << QUrl::fromLocalFile(ToQ(dir + Get_Correct_FsFile_Name(GetItemName(indices[i]))));
  _dragIndices = indices;
  _dragFolder = _folder;
  _dragTemp = temp;
  _dragUrls = urls;
  _dragFiles.Clear();
  _externalTemps.append(temp);  // the drop target may copy lazily

  auto *mime = new DragMimeData(this,
      {QStringLiteral("text/uri-list"), QStringLiteral("x-special/gnome-copied-files")});
  // KIO targets (Dolphin, the Plasma desktop) then call us to extract to
  // the destination, instead of copying the temp files
  if (!_dndExtract)
  {
    _dndExtract = new DndExtract(this);
    connect(_dndExtract, &DndExtract::ExtractRequested, this,
        &Panel::CopyDraggedFilesTo, Qt::QueuedConnection);
  }
  if (_dndExtract->IsRegistered())
  {
    mime->setData(QLatin1String(DndExtract::ServiceMimeType()), _dndExtract->Service().toUtf8());
    mime->setData(QLatin1String(DndExtract::PathMimeType()), _dndExtract->Path().toUtf8());
  }
  return mime;
}

// Wayland: the compositor tells the drag source about the drop
// (wl_data_source.dnd_drop_performed) before the target asks for the data.
// Qt reports it only through a signal of its private QWaylandDataSource, so
// the drag watches signals with Qt's signal-spy hook (QtCore's private
// qobject_p.h, the one GammaRay uses). It is looked up at run time: a link
// to a private symbol would tie the binary to one Qt minor version.
struct QSignalSpyCallbackSet
{
  typedef void (*BeginCallback)(QObject *caller, int signal_or_method_index, void **argv);
  typedef void (*EndCallback)(QObject *caller, int signal_or_method_index);
  BeginCallback signal_begin_callback, slot_begin_callback;
  EndCallback signal_end_callback, slot_end_callback;
};
typedef void (*RegisterSpyFunc)(QSignalSpyCallbackSet *callback_set);

static RegisterSpyFunc SpyRegistrar()
{
  static const RegisterSpyFunc f = reinterpret_cast<RegisterSpyFunc>(dlsym(RTLD_DEFAULT,
      "_Z32qt_register_signal_spy_callbacksP21QSignalSpyCallbackSet"));
  return f;
}

static bool g_watchingDragSignals;
static bool g_waylandDropPerformed;
static CProgressSync *g_dragSync;   // the extraction that a drag waits for

// Whether the drag is over a window of ours: then it's Qt and our own widgets
// that ask for the data, not another program.
class CDragOverSelf : public QObject
{
public:
  static bool Over;
  CDragOverSelf() { Over = true; qApp->installEventFilter(this); }
  ~CDragOverSelf() override { qApp->removeEventFilter(this); }
  bool eventFilter(QObject *obj, QEvent *ev) override
  {
    if (obj->isWindowType())
    {
      if (ev->type() == QEvent::DragEnter || ev->type() == QEvent::DragMove)
        Over = true;
      else if (ev->type() == QEvent::DragLeave)
        Over = false;
    }
    return false;
  }
};
bool CDragOverSelf::Over;

// the spy gets the signal index, which counts only the signals
static QMetaMethod SignalByIndex(const QMetaObject *mo, int signalIndex)
{
  for (int i = 0; i < mo->methodCount(); i++)
    if (mo->method(i).methodType() == QMetaMethod::Signal && signalIndex-- == 0)
      return mo->method(i);
  return QMetaMethod();
}

static void WatchDragSignals(QObject *sender, int signalIndex, void **argv)
{
  const QMetaObject *mo = sender->metaObject();
  if (qstrcmp(mo->className(), "QtWaylandClient::QWaylandDataSource") != 0)
    return;
  const QMetaMethod m = SignalByIndex(mo, signalIndex);
  // dndDropped(bool accepted, Qt::DropAction action)
  if (m.name() == "dndDropped" && argv && argv[1] && *static_cast<bool *>(argv[1]))
    g_waylandDropPerformed = true;
  // let go where nothing takes it: the files aren't needed any more
  else if (m.name() == "cancelled" && g_dragSync)
    g_dragSync->Set_Stopped(true);
}

// Wayland: Thunar, Nemo and Caja (GTK 3) read the URLs when the drag enters
// their window and don't ask again after the drop, so the files must be there
// by then. Dolphin reads them too, but calls DndExtract on a drop: it gets no
// files early. Qt 6.12 tells them apart: Qt's programs ask through the portal
// that it offers. With an older Qt, it is Dolphin if this is KDE's desktop.
bool Panel::HoverNeedsFiles() const
{
  if (!_inDrag || CDragOverSelf::Over || _dragPortalRequest || !g_watchingDragSignals
      || !QGuiApplication::platformName().startsWith(QLatin1String("wayland")))
    return false;
  static const bool canTell = QLibraryInfo::version() >= QVersionNumber(6, 12)
      || !qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains(QLatin1String("KDE"));
  return canTell;
}

bool Panel::DropHasHappened() const
{
  if (!_inDrag)
    return true;
  // Targets also read the URLs while the pointer moves over them, to decide
  // whether they accept the drop. Only a request after the drop needs the
  // files.
  // without the hook, any request may be the drop
  if (QGuiApplication::platformName().startsWith(QLatin1String("wayland")))
    return !g_watchingDragSignals || g_waylandDropPerformed;
  if (QGuiApplication::platformName() != QLatin1String("xcb"))
    return true;
  // X11: the drop comes after the button is released. Qt's own button
  // state is stale during a drag, so the X server is asked.
#ifdef Z7QT_HAVE_XCB
  if (auto *x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>())
  {
    xcb_connection_t *c = x11->connection();
    xcb_query_pointer_reply_t *r = xcb_query_pointer_reply(c,
        xcb_query_pointer(c, (xcb_window_t)window()->winId()), nullptr);
    if (r)
    {
      const bool down = (r->mask & (XCB_BUTTON_MASK_1 | XCB_BUTTON_MASK_2 | XCB_BUTTON_MASK_3)) != 0;
      free(r);
      return !down;
    }
  }
#endif
  return QGuiApplication::mouseButtons() == Qt::NoButton;
}

QVariant Panel::DragFileData(const QString &format)
{
  // the files must exist once the drop reads the URLs
  const bool dropped = DropHasHappened();
  const bool hover = !dropped && HoverNeedsFiles();
  _dragPortalRequest = false;
  // Asked again during the extraction: Qt's programs give up after 5 s on X11
  // (1 s on Wayland), and PCManFM-Qt then retries. It would copy files that
  // are only partly written.
  if (_dragExtracting || (hover && _dragExtractFailed))
    return QVariant();
  if ((dropped || hover) && _dragFiles.IsEmpty())
    if (!ExtractDragItemsToTemp())
    {
      _dragExtractFailed = true;
      return QVariant();
    }
  if (format == QLatin1String("text/uri-list"))
  {
    QVariantList list;
    for (const QUrl &u : _dragUrls)
      list << u;
    return list;
  }
  return QByteArray("copy\n") + QUrl::toStringList(_dragUrls, QUrl::FullyEncoded).join(QLatin1Char('\n')).toUtf8();
}

bool Panel::ExtractDragItemsToTemp()
{
  if (!_dragTemp || _dragFolder != _folder)
    return false;
  _dragExtracting = true;
  UString dir = ToU(_dragTemp->path());
  NName::NormalizeDirPathPrefix(dir);
  CCopyToOptions options;
  options.folder = dir;
  options.showErrorMessages = true;
  // the window would take the focus, which closes a menu that the target
  // shows on the drop (PCManFM-Qt)
  options.waitMode = true;
  options.syncPtr = &g_dragSync;
  bool usePassword = false;
  UString password;
  if (!_parentFolders.isEmpty())
  {
    usePassword = _parentFolders.back().UsePassword;
    password = _parentFolders.back().Password;
  }
  UStringVector messages;
  const CRecordVector<UInt32> indices = _dragIndices;
  const HRESULT res = CopyTo(options, indices, &messages, usePassword, password);
  _dragExtracting = false;
  if (!_inDrag)
  {
    // a drop that was reported meanwhile
    if (res == E_ABORT)
      _pendingDrops.clear();
    else
      QTimer::singleShot(0, this, &Panel::RunPendingDrops);
  }
  if (res != S_OK || !messages.IsEmpty())
    return false;
  if (!_parentFolders.isEmpty())
  {
    _parentFolders.back().UsePassword = usePassword;
    _parentFolders.back().Password = password;
  }
  _dragFiles.Clear();
  for (const QUrl &u : _dragUrls)
    _dragFiles.Add(ToU(u.toLocalFile()));
  return true;
}

void Panel::StartDrag()
{
  QMimeData *mime = CreateDragData();
  if (!mime)
    return;
  auto *drag = new QDrag(this);
  drag->setMimeData(mime);
  const int focused = FocusedRealIndex();
  if (focused >= 0)
  {
    const QIcon icon = IsItem_Folder((unsigned)focused) ? GetIconProvider().Folder()
        : GetIconProvider().ForFile(ToQ(GetItemName((unsigned)focused)));
    drag->setPixmap(icon.pixmap(32, 32));
  }
  static QSignalSpyCallbackSet spy = {WatchDragSignals, nullptr, nullptr, nullptr};
  const RegisterSpyFunc watch = QGuiApplication::platformName().startsWith(QLatin1String("wayland"))
      ? SpyRegistrar() : nullptr;
  g_waylandDropPerformed = false;
  g_watchingDragSignals = watch != nullptr;
  if (watch)
    watch(&spy);
  _inDrag = true;
  _dragExtractFailed = false;
  _dragPortalRequest = false;
  {
    CDragOverSelf overSelf;
    drag->exec(Qt::CopyAction, Qt::CopyAction);
  }
  _inDrag = false;
  if (watch)
    watch(nullptr);
  g_watchingDragSignals = false;
  RunPendingDrops();
}

void Panel::RunPendingDrops()
{
  const QStringList drops = _pendingDrops;
  _pendingDrops.clear();
  for (const QString &d : drops)
    CopyDraggedFilesTo(d);
}

void Panel::CopyDraggedFilesTo(const QString &dest)
{
  if (_inDrag || _dragExtracting)
  {
    // The copy runs a progress loop: not inside the drag's own loop. Nor
    // while the items are extracted to the temp folder, as both would read
    // the archive at once: KIO on X11 asks for the URLs, gives up after 5 s
    // and calls this.
    _pendingDrops << dest;
    return;
  }
  // KIO passes a local path, or a URL for other destinations
  QString dir = dest;
  QUrl network;
  if (!dir.startsWith(QLatin1Char('/')))
  {
    const QUrl url(dest);
    if (url.isLocalFile())
      dir = url.toLocalFile();
    else
    {
      // a network folder, shown by its address
      const QPointer<Panel> self(this);
      QString error;
      dir = url.isValid() && !url.scheme().isEmpty() ? KioFuseLocalPath(url, error) : QString();
      if (!self)
        return;
      if (dir.isEmpty())
      {
        UString s = LangString(IDS_OPERATION_IS_NOT_SUPPORTED) + L"\n" + ToU(dest);
        if (!error.isEmpty())
          s += L"\n\n" + ToU(error);
        MessageBox_Error(s);
        return;
      }
      network = url;
    }
  }
  // when the copy is over, whatever came of it
  struct CNotify
  {
    const QUrl &Url;
    ~CNotify() { if (!Url.isEmpty()) NotifyKdeFilesAdded(Url); }
  } notify = {network};
  CCopyToOptions options;
  options.folder = ToU(dir);
  NName::NormalizeDirPathPrefix(options.folder);
  options.showErrorMessages = true;
  bool usePassword = false;
  UString password;
  if (!_dragFiles.IsEmpty())
  {
    // already extracted for another target: copy those
    CRecordVector<UInt32> none;
    const UStringVector files = _dragFiles;  // a new drag may start meanwhile
    CopyTo(options, none, NULL, usePassword, password, &files);
    return;
  }
  // extract straight to the destination, as 7zFM does on a drop
  if (_dragIndices.IsEmpty() || _dragFolder != _folder)
    return;
  if (!_parentFolders.isEmpty())
  {
    usePassword = _parentFolders.back().UsePassword;
    password = _parentFolders.back().Password;
  }
  UStringVector messages;
  const CRecordVector<UInt32> indices = _dragIndices;
  if (CopyTo(options, indices, &messages, usePassword, password) == S_OK
      && !_parentFolders.isEmpty())
  {
    _parentFolders.back().UsePassword = usePassword;
    _parentFolders.back().Password = password;
  }
}

// ---------- properties ----------

void Panel::Properties()
{
  if (!_folder)
    return;
  CRecordVector<UInt32> indices;
  Get_ItemIndices_Operated(indices);
  CPropList list;
  GetFolderProperties(_folder, indices, list);
  ShowPropertiesDialog(this, ToQ(LangString(IDS_PROPERTIES)), list);
}

// ---------- status ----------

QString Panel::StatusText() const
{
  UInt64 size = 0;
  UInt32 numSelected = 0;
  for (const QModelIndex &i : _selection->selectedRows())
    if (!_model->IsParentRow(i.row()))
    {
      size += _model->ItemSize(i.row());
      numSelected++;
    }
  wchar_t num[32];
  if (numSelected != 0)
  {
    ConvertUInt32ToString(numSelected, num);
    QString t = ToQ(MyFormatNew(LangString(IDS_N_SELECTED_ITEMS), num));
    if (size != 0)
      t += QLatin1String("      ") + ToQ(ConvertSizeToString(size));
    return t;
  }
  ConvertUInt32ToString((UInt32)(_model->rowCount() - _model->NumParentRows()), num);
  return UiFormat(IDS_Z7QT_N_OBJECTS, QString::fromWCharArray(num));
}

// ---------- keys (PanelKey.cpp) ----------

bool Panel::eventFilter(QObject *obj, QEvent *ev)
{
  if (ev->type() != QEvent::KeyPress || (obj != _details && obj != _list))
    return QWidget::eventFilter(obj, ev);
  auto *ke = static_cast<QKeyEvent *>(ev);
  const Qt::KeyboardModifiers mods = ke->modifiers() & ~Qt::KeypadModifier;
  const bool ctrl = mods & Qt::ControlModifier;
  const bool alt = mods & Qt::AltModifier;
  const bool shift = mods & Qt::ShiftModifier;
  const bool keypad = ke->modifiers() & Qt::KeypadModifier;
  switch (ke->key())
  {
    case Qt::Key_Return:
    case Qt::Key_Enter:
      if (alt)
        Properties();
      else if (shift)
        OpenFocusedItemOutside();
      else
        OpenSelectedItems(true);
      return true;
    case Qt::Key_Backspace:
      OpenParentFolder();
      return true;
    case Qt::Key_Tab:
    case Qt::Key_Backtab:
      if (!ctrl && !alt)
      {
        emit TabPressed();
        return true;
      }
      break;
    case Qt::Key_Up:
      if (alt)
      {
        emit SetSameFolderRequested();
        return true;
      }
      break;
    case Qt::Key_Left:
    case Qt::Key_Right:
      if (alt)
      {
        emit SetSubFolderRequested();
        return true;
      }
      break;
    // F2..F7, Del, Ctrl+N, Ctrl+Z are window-wide menu shortcuts (MainWindow)
    case Qt::Key_PageDown:
      if (ctrl)
      {
        OpenFocusedItemAsInternal();
        return true;
      }
      break;
    case Qt::Key_PageUp:
      if (ctrl)
      {
        OpenParentFolder();
        return true;
      }
      break;
    case Qt::Key_Backslash:
    case Qt::Key_Slash:
      if (ctrl)
      {
        OpenRootFolder();
        return true;
      }
      break;
    case Qt::Key_Plus:
      if (keypad) { SelectByMask(true); return true; }
      break;
    case Qt::Key_Minus:
      if (keypad) { SelectByMask(false); return true; }
      break;
    case Qt::Key_Asterisk:
      if (keypad) { InvertSelection(); return true; }
      break;
    case Qt::Key_Insert:
    {
      const QModelIndex cur = _selection->currentIndex();
      if (cur.isValid())
      {
        if (!_model->IsParentRow(cur.row()))
          _selection->select(cur, QItemSelectionModel::Toggle | QItemSelectionModel::Rows);
        const QModelIndex next = _model->index(cur.row() + 1, 0);
        if (next.isValid())
          _selection->setCurrentIndex(next, QItemSelectionModel::NoUpdate);
      }
      return true;
    }
  }
  return QWidget::eventFilter(obj, ev);
}

// ---------- messages ----------

void Panel::MessageBox_Error(const UString &message)
{
  QMessageBox::critical(this, QStringLiteral("7-Zip"), ToQ(message));
}

void Panel::MessageBox_Error_HRESULT(HRESULT res)
{
  MessageBox_Error(HResultToMessage(res));
}
