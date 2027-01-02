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
#include "DragFolder.h"

#include "FileFolderPluginOpen.h"
#include "FolderModel.h"
#include "FsFolder.h"
#include "IconProvider.h"
#include "ListFormat.h"
#include "Messages.h"
#include "Network.h"
#include "PanelProperties.h"
#include "PropertiesDialog.h"
#include "QtConv.h"
#include "RootFolder.h"
#include "UiHooksQt.h"
#include "UiLang.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QScrollBar>
#include <QDateTime>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QThread>
#include <QTimer>
#include <QMimeData>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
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
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QStackedWidget>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <deque>
#include <unordered_set>

#include <sys/stat.h>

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
  // alternative selection mode: neither a click nor a key selects by itself
  QItemSelectionModel::SelectionFlags selectionCommand(const QModelIndex &index, const QEvent *e) const override
  {
    return Owner && Owner->IsAltSelection() ? QItemSelectionModel::NoUpdate : TBase::selectionCommand(index, e);
  }
  void keyPressEvent(QKeyEvent *e) override
  {
    const QPersistentModelIndex from = this->currentIndex();
    TBase::keyPressEvent(e);
    if (Owner && Owner->IsAltSelection())
      Owner->AltCursorKey(from, e);
  }
  void contextMenuEvent(QContextMenuEvent *e) override
  {
    if (!Owner)
      return;
    if (e->reason() == QContextMenuEvent::Mouse && _rightPressed)
    {
      // it comes with the press here: shown on the release, if that isn't
      // the end of a drag
      _menuPos = e->pos();
      _menuGlobalPos = e->globalPos();
      _menuWaits = true;
      return;
    }
    Owner->ShowItemMenu(e->reason() == QContextMenuEvent::Keyboard ? nullptr : e);
  }
  void mousePressEvent(QMouseEvent *e) override
  {
    _menuWaits = false;
    const bool onItem = this->indexAt(e->position().toPoint()).isValid();
    _rightPressed = e->button() == Qt::RightButton && onItem;
    TBase::mousePressEvent(e);
    if (Owner)
      Owner->SetCursorSelected(onItem);
  }
  void mouseReleaseEvent(QMouseEvent *e) override
  {
    if (Owner)
      Owner->ClickModifiers = e->modifiers();
    TBase::mouseReleaseEvent(e);
    if (e->button() != Qt::RightButton)
      return;
    _rightPressed = false;
    if (_menuWaits && Owner)
    {
      _menuWaits = false;
      const QContextMenuEvent menu(QContextMenuEvent::Mouse, _menuPos, _menuGlobalPos, e->modifiers());
      Owner->ShowItemMenu(&menu);
    }
  }
  void startDrag(Qt::DropActions) override
  {
    const bool right = _rightPressed;
    _rightPressed = _menuWaits = false;
    if (Owner)
      Owner->StartDrag(right);
  }
  void dragEnterEvent(QDragEnterEvent *e) override { Owner->DragEntered(e); }
  void dragMoveEvent(QDragMoveEvent *e) override
  {
    Owner->DragOver(e, this);
    const int margin = this->autoScrollMargin(), y = e->position().toPoint().y();
    if (y < margin || y >= this->viewport()->height() - margin)
      this->startAutoScroll();
  }
  void scrollContentsBy(int dx, int dy) override
  {
    TBase::scrollContentsBy(dx, dy);
    if (Owner)
      Owner->DragScrolled(this);
  }
  void dragLeaveEvent(QDragLeaveEvent *) override { this->stopAutoScroll(); Owner->DragLeft(); }
  void dropEvent(QDropEvent *e) override { this->stopAutoScroll(); Owner->Drop(e, this); }
private:
  bool _rightPressed = false, _menuWaits = false;
  QPoint _menuPos, _menuGlobalPos;
};

class CDetailsView : public CDragView<QTreeView>
{
protected:
  void drawRow(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
  {
    QTreeView::drawRow(painter, option, index);
    // the part of the row after the last column, which has no cell
    const int x = header()->length() - header()->offset();
    if (Owner && Owner->IsAltSelection() && x < option.rect.right())
      painter->fillRect(QRect(QPoint(x, option.rect.top()), option.rect.bottomRight()),
          Owner->AltRowBrush(index.row(), option.palette));
  }
};

// Draws the grid lines: a style sheet's hide the selected items' names in some
// styles. In the alternative selection mode the cursor has the selection's
// color, and the selected items have their own, as upstream's OnCustomDraw.
class CItemDelegate : public QStyledItemDelegate
{
  const Panel *_panel;
public:
  bool DrawGrid = false;
  CItemDelegate(Panel *panel): QStyledItemDelegate(panel), _panel(panel) {}
  void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
  {
    QStyledItemDelegate::paint(painter, option, index);
    if (!DrawGrid)
      return;
    const QRect r = option.rect;
    painter->save();
    painter->setPen(option.palette.color(QPalette::Midlight));
    painter->drawLine(r.topRight(), r.bottomRight());
    painter->drawLine(r.bottomLeft(), r.bottomRight());
    painter->restore();
  }
protected:
  void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override
  {
    QStyledItemDelegate::initStyleOption(option, index);
    if (!_panel->IsAltSelection())
      return;
    option->state.setFlag(QStyle::State_Selected, _panel->IsAltCursor(index.row()));
    if (_panel->IsAltMarked(index.row()))
    {
      option->backgroundBrush = _panel->AltMarkColor(option->palette);
      // the cursor's color hides it: bold text shows it there
      option->font.setBold(_panel->IsAltCursor(index.row()));
    }
  }
};

}

// beside the list: the address bar, the status bar
void Panel::dragEnterEvent(QDragEnterEvent *e) { DragEntered(e); }
void Panel::dragMoveEvent(QDragMoveEvent *e) { DragOver(e, nullptr); }
void Panel::dragLeaveEvent(QDragLeaveEvent *) { DragLeft(); }
void Panel::dropEvent(QDropEvent *e) { Drop(e, nullptr); }

Panel::Panel(QWidget *parent): QWidget(parent)
{
  setAcceptDrops(true);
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

  auto *details = new CDetailsView;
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
    const QVector<FolderModel::CColumn> &cols = _model->Columns();
    if (section >= 0 && section < cols.size())
      SortBy(cols[section].ID);
  });

  auto *list = new CDragView<QListView>;
  list->Owner = this;
  _list = list;
  _list->setModel(_model);
  _list->setUniformItemSizes(true);
  _list->setSelectionMode(QAbstractItemView::ExtendedSelection);
  // whole rows, as _details: selectedRows() skips rows selected in part
  _list->setSelectionBehavior(QAbstractItemView::SelectRows);
  _list->setEditTriggers(QAbstractItemView::NoEditTriggers);
  _list->setDragEnabled(true);
  _list->setResizeMode(QListView::Adjust);

  // one selection model shared by both views, so switching views keeps it
  _selection = _details->selectionModel();
  _list->setSelectionModel(_selection);
  connect(_selection, &QItemSelectionModel::selectionChanged, this, [this]() { UpdateStatus(); });
  connect(_selection, &QItemSelectionModel::currentChanged, this, [this]() {
    _cursorSelected = true;
    UpdateCursor();
  });

  for (QAbstractItemView *v : { (QAbstractItemView *)_details, (QAbstractItemView *)_list })
  {
    v->installEventFilter(this);
    v->setItemDelegate(new CItemDelegate(this));
    connect(v, &QAbstractItemView::activated, this, [this](const QModelIndex &) { OnActivated(); });
    connect(v, &QAbstractItemView::clicked, this, [this](const QModelIndex &i) {
      if (_altSelection)
        AltClick(i.row(), ClickModifiers);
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

  // as wide as upstream's parts, and cut off in a narrow panel
  auto *statusLay = new QHBoxLayout;
  statusLay->setContentsMargins(4, 0, 4, 2);
  static const int kWidths[4] = { 220, 100, 100, 180 };
  for (unsigned i = 0; i < 4; i++)
  {
    _status[i] = new QLabel;
    _status[i]->setObjectName(QStringLiteral("z7qtStatus%1").arg(i));
    _status[i]->setTextFormat(Qt::PlainText);
    _status[i]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    statusLay->addWidget(_status[i], kWidths[i]);
  }

  StyleNotice();
  SetTexts();

  auto *lay = new QVBoxLayout(this);
  lay->setContentsMargins(0, 0, 0, 0);
  lay->setSpacing(2);
  lay->addLayout(top);
  lay->addWidget(_notice);
  lay->addWidget(_stack);
  lay->addLayout(statusLay);

  auto *timer = new QTimer(this);
  connect(timer, &QTimer::timeout, this, &Panel::OnTimer);
  timer->start(1000);  // upstream kTimerElapse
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
  if (_drag)
    _drag->Folder.Release();
  _drag.reset();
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
  SetAltSelection(st.AlternativeSelection);
  static_cast<CItemDelegate *>(_details->itemDelegate())->DrawGrid = st.ShowGrid;
  _details->viewport()->update();
  _singleClick = st.SingleClick;
  _model->SetRealIcons(st.ShowRealFileIcons);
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
  (_parentFolders.isEmpty() ? _flatModeForDisk : _flatModeForArc) = flat;
  if (_folder)
  {
    CMyComPtr<IFolderSetFlatMode> setFlat;
    _folder.QueryInterface(IID_IFolderSetFlatMode, &setFlat);
    if (setFlat)
      setFlat->SetFlatMode(BoolToInt(flat));
  }
  RefreshListCtrl(state);
}

bool Panel::CanFlat() const
{
  CMyComPtr<IFolderSetFlatMode> setFlat;
  if (_folder)
    _folder.QueryInterface(IID_IFolderSetFlatMode, &setFlat);
  return setFlat != NULL;
}

void Panel::FocusAddressBar()
{
  _address->setFocus();
  _address->lineEdit()->selectAll();
}

void Panel::ShowAddressList()
{
  FocusAddressBar();
  _address->showPopup();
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

bool Panel::IsNetFolder() const { return GetFolderTypeID() == L"NetFolder"; }

UString Panel::GetNetItemUrl(unsigned index) const
{
  NCOM::CPropVariant prop;
  if (_folder->GetProperty(index, kpidPath, &prop) != S_OK || prop.vt != VT_BSTR)
    return UString();
  return prop.bstrVal;
}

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

  // 7zfm-qt: a network address, by the local path the desktop has for it
  if (IsNetworkUrl(ToQ(path)))
  {
    QString error;
    bool isServer = false;
    const QString local = MountNetworkUrl(ToQ(path), error, isServer);
    if (!local.isEmpty())
      path = ToU(local);
    else if (!isServer)
    {
      openRes.ErrorMessage = ToU(QUrl(ToQ(path)).toDisplayString() + QStringLiteral("\n\n") + error);
      return E_FAIL;
    }
  }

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
      _folder->BindToFolder(path.Ptr(), &newFolder);
    }
    else if (fileInfo.IsDir())
    {
      NName::NormalizeDirPathPrefix(sysPath);
      _folder->BindToFolder(sysPath.Ptr(), &newFolder);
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
        _folder->BindToFolder(fs2us(dirPrefix).Ptr(), &newFolder);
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
    _folder->BindToFolder(s.Ptr(), &newFolder);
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
    std::shared_ptr<QTemporaryDir> tempDir;
    COpenResult openRes;
    if (!NewNestedTemp(index, tfi, tempDir)
        || OpenAsArc(subStream, tfi, _currentFolderPrefix + tfi.RelPath, UString(), openRes) != S_OK)
      break;
    _parentFolders.back().TempDir = tempDir;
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
  const CMyComPtr<IFolderFolder> oldFolder = _folder;
  const HRESULT res = BindToPath(s, UString(), openRes);
  if (res != S_OK && res != E_ABORT && !openRes.ErrorMessage.IsEmpty())
    MessageBox_Error(openRes.ErrorMessage);
  else if (res != S_OK && res != E_ABORT && res != S_FALSE)
    MessageBox_Error_HRESULT(res);
  if (res != S_OK && _folder && _folder == oldFolder && IsNetworkUrl(ToQ(s)))
  {
    // the address wasn't reached: a network folder needn't be read again
    LoadFullPathAndShow();
    return res;
  }
  if (!_folder)
    SetToRootFolder();
  RefreshListCtrl();
  return res;
}

// FM.cpp WM_CREATE: an archive named on the command line that cannot be
// opened (wrong password, not an archive) is reported. Upstream then quits;
// here the panel stays on the archive's folder.
HRESULT Panel::BindToStartPath(const UString &path, const UString &arcFormat)
{
  const bool needOpenArc = NFind::DoesFileExist_FollowLink(us2fs(path));
  COpenResult openRes;
  const HRESULT res = BindToPath(path, arcFormat, openRes);
  if (res != E_ABORT && ((needOpenArc && !openRes.ArchiveIsOpened) || res != S_OK))
  {
    UString m ("Error");
    if (res == S_FALSE || res == S_OK)
      m = MyFormatNew(openRes.Encrypted ?
            IDS_CANT_OPEN_ENCRYPTED_ARCHIVE :
            IDS_CANT_OPEN_ARCHIVE,
          path);
    else if (IsNetworkUrl(ToQ(path)) && !openRes.ErrorMessage.IsEmpty())
      m.Empty();
    else
      m = HResultToMessage(res);
    if (!openRes.ErrorMessage.IsEmpty())
    {
      if (!m.IsEmpty())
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

bool Panel::CloseOneLevel()
{
  bool ok;
  ReleaseFolder();
  {
    CFolderLink &link = _parentFolders.back();
    if (link.ParentFolder)
      SetNewFolder(link.ParentFolder);
    ok = AskWriteBack(link);
  }
  _parentFolders.removeLast();
  if (_parentFolders.isEmpty())
    _flatMode = _flatModeForDisk;
  return ok;
}

// whether a nested archive's temp file isn't what was opened. One opened from
// a stream has such a file only after a change.
static bool IsChanged(const CFolderLink &link)
{
  NFind::CFileInfo fi;
  return link.NeedDelete && link.ParentFolder && link.FileIndex != (UInt32)(Int32)-1
      && fi.Find(link.FilePath)
      && (fi.Size != link.FileInfo.Size || Compare_FiTime(&fi.MTime, &link.FileInfo.MTime) != 0);
}

bool Panel::WriteBackNested()
{
  bool changed = false;
  for (const CFolderLink &link : _parentFolders)
    if (IsChanged(link))
      changed = true;
  if (!changed)
    return true;
  bool ok = true;
  while (ok && _parentFolders.size() > 1)
    ok = CloseOneLevel();
  LoadFullPath();
  RefreshListCtrl();
  return ok;
}

// upstream OpenParentArchiveFolder(): a nested archive that was changed (items
// added, deleted, renamed), which its temp file has, is offered back to the
// archive it came from.
bool Panel::AskWriteBack(const CFolderLink &link)
{
  if (_destroying || !IsChanged(link))
    return true;
  const UString message = MyFormatNew(IDS_WANT_UPDATE_MODIFIED_FILE, link.RelPath);
  if (QMessageBox::question(this, QStringLiteral("7-Zip"), ToQ(message),
      QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
    return true;
  CMyComPtr<IFolderOperations> ops;
  link.ParentFolder.QueryInterface(IID_IFolderOperations, &ops);
  // the parent archive's password: the level below this one
  CFolderOpPassword pw;
  if (_parentFolders.size() >= 2)
  {
    const CFolderLink &parent = _parentFolders[_parentFolders.size() - 2];
    pw.UsePassword = parent.UsePassword;
    pw.Password = parent.Password;
  }
  const HRESULT res = ops ? FolderOp_CopyFromFile(ops, link.FileIndex,
      fs2us(link.FilePath), link.RelPath, pw) : E_NOTIMPL;
  if (res == S_OK)
    return true;
  // (the progress window has shown why.) The changed archive stays there until
  // the program ends.
  _externalTemps.append(link.TempDir);
  MessageBox_Error(MyFormatNew(IDS_CANNOT_UPDATE_FILE, fs2us(link.FilePath)));
  return false;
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
  _flatMode = _flatModeForArc;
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

  if (opRes.Encrypted || res != S_FALSE || _reportNotArchive)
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
  if (!useEditor)
  {
    // folders: their size
    CMyComPtr<IFolderCalcItemFullSize> calc;
    if (_folder)
      _folder.QueryInterface(IID_IFolderCalcItemFullSize, &calc);
    if (calc)
    {
      CRecordVector<UInt32> selected, indices;
      UStringVector names;
      Get_ItemIndices_OperatedOrFocused(selected);
      FOR_VECTOR (i, selected)
        if (IsItem_Folder(selected[i]))
        {
          indices.Add(selected[i]);
          names.Add(GetFsPath() + GetItemRelPath(selected[i]));
        }
      if (!indices.IsEmpty())
      {
        const HRESULT res = FolderOp_CalcFullSize(calc, indices, names);
        if (res != S_OK && res != E_ABORT)
          MessageBox_Error_HRESULT(res);
        _model->UpdateCells();
        UpdateStatus();
        return;
      }
    }
  }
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
  // PanelItemOpen.cpp (IsVirus_Message): an override or a long run of
  // blank characters can hide the extension. Check every external launch.
  static const QRegularExpression padding(QStringLiteral(
      "[\\s\u00ad\u034f\u061c\u115f\u1160\u180e\u200b-\u200f\u202a-\u202e"
      "\u2060-\u2064\u2066-\u2069\u2800\u3164\ufeff\uffa0]{5,}"),
      QRegularExpression::UseUnicodePropertiesOption);
  QString name = QFileInfo(file).fileName();
  const bool hasPadding = name.contains(padding);
  if (hasPadding || name.contains(QChar(0x202e)))
  {
    QString warning = ToQ(LangString(IDS_VIRUS));
    if (!hasPadding)
      warning.remove(QRegularExpression(QStringLiteral("\\s*\\([^)]*\\)")));
    name.replace(QChar(0x202e), QStringLiteral("[RLO]"));
    name.replace(padding, QStringLiteral("..."));
    QMessageBox box(QMessageBox::Critical, QStringLiteral("7-Zip"), warning,
        QMessageBox::Ok, this);
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText(name);
    box.exec();
    return false;
  }
  if (editMode)
  {
    // upstream: F3 uses the configured Viewer, F4 the Editor (Options > Editor)
    UString command;
    ReadRegEditor(useEditor, command);
    if (!command.IsEmpty())
    {
      if (DesktopLaunch::RunCommand(ToQ(command), {file}))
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

// a folder for the item's temp file, and where that will be
bool Panel::NewNestedTemp(unsigned index, CTempFileInfo &tfi, std::shared_ptr<QTemporaryDir> &dir)
{
  dir = CreateTempDir();
  if (!dir)
    return false;
  tfi.FileIndex = index;
  tfi.RelPath = GetItemRelPath(index);
  tfi.FolderPath = QToFs(dir->path());
  tfi.FilePath = tfi.FolderPath;
  NName::NormalizeDirPathPrefix(tfi.FilePath);
  tfi.FilePath += us2fs(Get_Correct_FsFile_Name(GetItemName(index)));
  tfi.NeedDelete = true;
  return true;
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

  std::shared_ptr<QTemporaryDir> tempDirectory;
  CTempFileInfo tempFileInfo;
  if (!NewNestedTemp(index, tempFileInfo, tempDirectory))
  {
    MessageBox_Error(LangString(IDS_Z7QT_CANNOT_CREATE_TEMP));
    return;
  }
  const FString tempFilePath = tempFileInfo.FilePath;
  FString tempDirNorm = tempFileInfo.FolderPath;
  NName::NormalizeDirPathPrefix(tempDirNorm);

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
          // the nested item is opened in place: nothing is extracted. Its
          // temp file is for changes.
          HRESULT res = OpenAsArc_Msg(subStream, tempFileInfo, fullVirtPath, type ? type : L"");
          if (res == S_OK)
          {
            _parentFolders.back().TempDir = tempDirectory;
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
      const HRESULT res = OpenAsArc_Msg(bufInStream, tempFileInfo, fullVirtPath, type ? type : L"");
      if (res == S_OK)
      {
        _parentFolders.back().TempDir = tempDirectory;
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
      e.CanModify = CanModify();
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
  if (IsNetFolder())
  {
    BindToPathAndRefresh(GetNetItemUrl(index));
    return;
  }
  CMyComPtr<IFolderFolder> newFolder;
  const HRESULT res = _folder->BindToFolder(index, &newFolder);
  if (res != S_OK)
  {
    if (res != E_ABORT)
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

// the selected items, in any order; in the alternative mode the one with the
// cursor if there are none
QModelIndexList Panel::OperatedRows(bool withCursor) const
{
  QModelIndexList rows = _selection->selectedRows();
  for (qsizetype i = 0; i < rows.size(); i++)
    if (_model->IsParentRow(rows[i].row()))
      rows.removeAt(i--);
  const QModelIndex cur = _selection->currentIndex();
  if (withCursor && rows.isEmpty() && cur.isValid() && IsAltCursor(cur.row()) && !_model->IsParentRow(cur.row()))
    rows << _model->index(cur.row(), 0);
  return rows;
}

void Panel::Get_ItemIndices_Operated(CRecordVector<UInt32> &indices) const
{
  indices.Clear();
  for (const QModelIndex &i : OperatedRows())
    indices.Add(_model->RealIndex(i.row()));
  indices.Sort([](const UInt32 *a, const UInt32 *b, void *) { return MyCompare(*a, *b); }, NULL);
}

// A flat view of a file-system folder lists folders and what is in them. What
// is in a folder that is among (indices) goes with that folder, so it is taken
// out here, or it would be copied twice or not be found after a delete.
// (An archive's flat view takes folders without their contents.)
void Panel::RemoveItemsInFolders(CRecordVector<UInt32> &indices) const
{
  if (!_flatMode || !IsFSFolder())
    return;
  std::unordered_set<std::wstring> folders;
  FOR_VECTOR (i, indices)
    if (IsItem_Folder(indices[i]))
      folders.emplace(GetItemRelPath(indices[i]).Ptr());
  if (folders.empty())
    return;
  CRecordVector<UInt32> res;
  FOR_VECTOR (i, indices)
  {
    const std::wstring path = GetItemRelPath(indices[i]).Ptr();
    bool isInside = false;
    for (size_t pos = path.find(L'/'); pos != std::wstring::npos && !isInside; pos = path.find(L'/', pos + 1))
      isInside = folders.count(path.substr(0, pos)) != 0;
    if (!isInside)
      res.Add(indices[i]);
  }
  indices = res;
}

void Panel::Get_ItemIndices_OperSmart(CRecordVector<UInt32> &indices) const
{
  Get_ItemIndices_Operated(indices);
  if (!indices.IsEmpty())
    return;
  UInt32 numItems = 0;
  if (!_folder || _folder->GetNumberOfItems(&numItems) != S_OK)
    return;
  indices.ClearAndReserve(numItems);
  for (UInt32 i = 0; i < numItems; i++)
    indices.AddInReserved(i);
}

void Panel::Get_ItemIndices_OperatedOrFocused(CRecordVector<UInt32> &indices) const
{
  Get_ItemIndices_Operated(indices);
  if (!indices.IsEmpty())
    return;
  const int focused = FocusedRealIndex();
  if (focused >= 0)
    indices.Add((UInt32)focused);
}

void Panel::OpenSelectedItems(bool tryInternal)
{
  CRecordVector<UInt32> indices;
  Get_ItemIndices_OperatedOrFocused(indices);
  // the ".." item goes up (upstream OnItemActivated), with nothing selected:
  // in the alternative mode other items can be
  if ((indices.IsEmpty() || (_altSelection && _cursorSelected && tryInternal))
      && _model->IsParentRow(_selection->currentIndex().row()))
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

void Panel::OpenSelectedAsArchive(const wchar_t *type)
{
  CRecordVector<UInt32> indices;
  Get_ItemIndices_Operated(indices);
  if (indices.Size() == 1 && !IsItem_Folder(indices[0]))
  {
    _reportNotArchive = true;
    OpenItem(indices[0], true, false, type);
    _reportNotArchive = false;
  }
}

// ---------- context menu (PanelMenu.cpp; the menu is in ItemMenu.cpp) ----------

static bool GetFolderBool(IFolderFolder *folder, PROPID propID)
{
  NCOM::CPropVariant prop;
  return folder && folder->GetFolderProperty(propID, &prop) == S_OK
      && prop.vt == VT_BOOL && prop.boolVal != VARIANT_FALSE;
}

// A nested archive is changed with the one that holds it.
bool Panel::CanModify() const
{
  if (!_folderOperations)
    return false;
  for (const CFolderLink &link : _parentFolders)
    if (GetFolderBool(link.ParentFolder, kpidReadOnly))
      return false;
  return true;
}

Panel::CItemMenuState Panel::GetItemMenuState(bool useFocused) const
{
  CItemMenuState st;
  CRecordVector<UInt32> indices;
  Get_ItemIndices_Operated(indices);
  st.NumSelected = indices.Size();
  if (useFocused)
    Get_ItemIndices_OperatedOrFocused(indices);
  st.NumItems = indices.Size();
  st.OnParentItem = useFocused && indices.IsEmpty() && _model->IsParentRow(_selection->currentIndex().row());
  st.ThereAreDirs = false;
  FOR_VECTOR (i, indices)
    if (IsItem_Folder(indices[i]))
    {
      st.ThereAreDirs = true;
      break;
    }
  st.IsFs = IsFSFolder();
  st.IsHash = GetFolderBool(_folder, kpidIsHash);
  // upstream CPanel::IsThereReadOnlyFolder
  st.ReadOnly = !CanModify() || GetFolderBool(_folder, kpidReadOnly);
  return st;
}

void Panel::ShowItemMenu(const QContextMenuEvent *e)
{
  if (!_folder || FolderAccess_IsBlocked())
    return;
  QAbstractItemView *v = CurrentView();
  QPoint pos;
  if (e)
  {
    // the menu is for the item under the mouse, or for all selected if it is
    // one of them (Qt's press selects it, but not with Shift or Ctrl); beside
    // the items the menu is the folder's
    // (the alternative mode leaves them: the press has moved the cursor)
    const QModelIndex i = v->indexAt(e->pos());
    if (_altSelection)
      {}
    else if (!i.isValid())
      _selection->clearSelection();
    else if (!_selection->isSelected(i))
      _selection->setCurrentIndex(i, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    pos = e->globalPos();
  }
  else
  {
    const QModelIndex cur = _selection->currentIndex();
    if (cur.isValid() && (_selection->hasSelection() || IsAltCursor(cur.row())))
    {
      v->scrollTo(cur);
      const QRect r = v->visualRect(_model->index(cur.row(), 0));
      pos = QPoint(r.left() + r.height() / 2, r.center().y());
    }
    pos = v->viewport()->mapToGlobal(pos);
  }
  emit ItemMenuRequested(pos);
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
  s.SelectFocused = true;
  s.SelectedNames.Clear();
  const QModelIndex cur = _selection->currentIndex();
  if (cur.isValid())
  {
    s.FocusedItem = cur.row();
    s.FocusedName = _model->ItemRelPath(cur.row());
    s.FocusedName_Defined = true;
    s.SelectFocused = _altSelection ? _cursorSelected : _selection->isSelected(cur);
  }
  for (const QModelIndex &i : _selection->selectedRows())
    if (!_model->IsParentRow(i.row()))
      s.SelectedNames.Add(_model->ItemRelPath(i.row()));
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

// A flat view of a big tree takes long, so it can be stopped: that turns the
// flat view off.
HRESULT Panel::LoadItems()
{
  if (_flatMode && IsFSFolder())
  {
    const HRESULT res = FolderOp_LoadItems(static_cast<NFsFolder::CFsFolder *>((IFolderFolder *)_folder));
    if (res != E_ABORT)
      return res;
    _flatMode = _flatModeForDisk = false;
    SetNewFolder(CMyComPtr<IFolderFolder>(_folder));
  }
  return _folder->LoadItems();
}

void Panel::RefreshListCtrl(const CSelectedState &state)
{
  if (!_folder)
    return;
  SaveListViewInfo();
  QScrollBar *const bars[] = { CurrentView()->verticalScrollBar(), CurrentView()->horizontalScrollBar() };
  const int scrolled[] = { bars[0]->value(), bars[1]->value() };
  const bool wasEmpty = _model->rowCount() <= _model->NumParentRows();
  const HRESULT res = state.CalledFromTimer ? _model->Refresh() : LoadItems();
  if (res != S_OK)
  {
    if (state.CalledFromTimer && !NFind::DoesDirExist_FollowLink(us2fs(_currentFolderPrefix)))
    {
      // the folder was deleted: go to the nearest one above it
      BindToPathAndRefresh(UString(_currentFolderPrefix));
      return;
    }
    // not again from the timer for a folder that still can't be read
    if (!state.CalledFromTimer || !wasEmpty)
      MessageBox_Error_HRESULT(res);
  }
  // as upstream: no ".." in the root folder (the drives)
  if (!state.CalledFromTimer)
    _model->SetFolder(_folder, _showDots && !IsRootFolder());
  InitColumns();
  const int nCols = _model->columnCount();

  QItemSelection sel;
  int focusRow = -1;
  if (!state.SelectedNames.IsEmpty())
  {
    std::unordered_set<std::wstring> names;
    FOR_VECTOR (i, state.SelectedNames)
      names.emplace(state.SelectedNames[i].Ptr());
    // one range for each run of rows: Qt is slow with thousands of ranges
    int first = -1;
    const int numRows = _model->rowCount();
    for (int row = _model->NumParentRows(); row <= numRows; row++)
    {
      const bool selected = row < numRows && names.count(_model->ItemRelPath(row).Ptr()) != 0;
      if (selected && first < 0)
        first = row;
      else if (!selected && first >= 0)
      {
        sel.select(_model->index(first, 0), _model->index(row - 1, nCols - 1));
        first = -1;
      }
    }
  }
  if (state.FocusedName_Defined)
    focusRow = _model->RowOfRelPath(state.FocusedName);
  // the item that takes the place of a deleted one is only focused, as
  // upstream: another Del must not delete it too
  const bool focusedFound = focusRow >= 0;
  if (focusRow < 0 && state.FocusedItem >= 0)
    focusRow = qMin(state.FocusedItem, _model->rowCount() - 1);
  if (focusRow < 0 && _model->rowCount() > 0)
    focusRow = 0;
  if (focusRow >= 0)
  {
    _selection->setCurrentIndex(_model->index(focusRow, 0), QItemSelectionModel::NoUpdate);
    _cursorSelected = state.SelectFocused && focusedFound;
    if (sel.isEmpty() && _cursorSelected && !_altSelection)
      sel.select(_model->index(focusRow, 0), _model->index(focusRow, nCols - 1));
    if (!state.CalledFromTimer)
      CurrentView()->scrollTo(_model->index(focusRow, 0));
  }
  _selection->select(sel, QItemSelectionModel::ClearAndSelect);

  if (state.CalledFromTimer)
  {
    // the list stays where the user has scrolled it to, and the address bar
    // may have a path that is being typed
    CurrentView()->doItemsLayout();
    for (unsigned i = 0; i < 2; i++)
      bars[i]->setValue(scrolled[i]);
  }
  else
    LoadFullPathAndShow();
  UpdateStatus();
}

// Not while anything else goes on: a dialog, a menu or an operation may hold
// the indices of the items, and a mouse button may be selecting or dragging.
// A dialog that has just closed isn't active any more, but its event loop can
// still get here before the code that opened it goes on: hence loopLevel().
void Panel::OnTimer()
{
  if (!_autoRefresh || !_folder || !isVisible() || _inDrag
      || QThread::currentThread()->loopLevel() > 1
      || FolderAccess_IsBlocked()
      || QApplication::activeModalWidget() || QApplication::activePopupWidget()
      || QGuiApplication::mouseButtons() != Qt::NoButton)
    return;
  // a name that is being edited in place
  if (CurrentView()->viewport()->findChild<QLineEdit *>())
    return;
  // a big folder that changes all the time doesn't take all the time
  if (_refreshPause != 0 && _sinceRefresh.elapsed() < _refreshPause)
    return;
  CMyComPtr<IFolderWasChanged> folderWasChanged;
  _folder.QueryInterface(IID_IFolderWasChanged, &folderWasChanged);
  Int32 wasChanged = 0;
  if (!folderWasChanged || folderWasChanged->WasChanged(&wasChanged) != S_OK || wasChanged == 0)
    return;
  CSelectedState state;
  SaveSelectedState(state);
  state.CalledFromTimer = true;
  _sinceRefresh.start();
  RefreshListCtrl(state);
  _refreshPause = _sinceRefresh.restart() * 10;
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

static bool IsTimeProp(PROPID propID)
{
  return propID == kpidMTime || propID == kpidCTime || propID == kpidATime || propID == kpidChangeTime;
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

  const int timeWidth = TimeColumnWidth();
  for (int c = 0; c < cols.size(); c++)
    if (IsTimeProp(cols[c].ID))
      width[c] = qMax(width[c], timeWidth);

  for (int vis = 0; vis < order.size(); vis++)
  {
    const int logical = order[vis];
    const int curVisual = h->visualIndex(logical);
    if (curVisual != vis)
      h->moveSection(curVisual, vis);
    h->setSectionHidden(logical, !visible[logical]);
    h->resizeSection(logical, width[logical]);
  }

  if (_listViewInfo.IsLoaded && _model->CanSortBy(_listViewInfo.SortID)
      && (_listViewInfo.SortID != _model->SortPropID() || _listViewInfo.Ascending != _model->SortAscending()))
    _model->SortByPropID(_listViewInfo.SortID, _listViewInfo.Ascending);
  ShowSortIndicator();
  _needSaveInfo = true;
}

void Panel::ShowSortIndicator()
{
  // no column has it when sorted by extension or not at all
  _details->header()->setSortIndicator(_model->SortColumn(),
      _model->SortAscending() ? Qt::AscendingOrder : Qt::DescendingOrder);
}

// upstream CPanel::SortItemsWithPropID
void Panel::SortBy(PROPID propID)
{
  _model->SortBy(propID);
  ShowSortIndicator();
  if (CurrentView()->currentIndex().isValid())
    CurrentView()->scrollTo(CurrentView()->currentIndex());
}

PROPID Panel::SortPropID() const { return _model->SortPropID(); }

// ---------- timestamps (upstream CApp::SetTimestampLevel) ----------

int Panel::TimestampLevel() const { return _model->TimestampLevel(); }

// what more than the minutes, which fit the default width, take; else 0
int Panel::TimeColumnWidth() const
{
  if (_model->TimestampLevel() <= kTimestampPrintLevel_MIN)
    return 0;
  FILETIME ft;
  NTime::GetCurUtcFileTime(ft);
  char s[64];
  if (!ConvertUtcFileTimeToString2(ft, 0, s, _model->TimestampLevel()))
    return 0;
  return _details->fontMetrics().horizontalAdvance(QString::fromLatin1(s)) + 20;
}

void Panel::SetTimestampLevel(int level)
{
  _model->SetTimestampLevel(level);
  const int width = TimeColumnWidth();
  QHeaderView *h = _details->header();
  const QVector<FolderModel::CColumn> &cols = _model->Columns();
  for (int c = 0; c < cols.size(); c++)
    if (IsTimeProp(cols[c].ID) && !h->isSectionHidden(c) && h->sectionSize(c) < width)
      h->resizeSection(c, width);
  UpdateStatus();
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
  while (_address->count() > 100)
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
    // (not the view's selectAll(): with some Qt versions it asks
    // selectionCommand(), and it takes the ".." item)
    MarkRows(0, _model->rowCount() - 1, QItemSelectionModel::ClearAndSelect);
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
  SelectRows([this, &m](int row) { return DoesWildcardMatchName(m, _model->ItemName(row)); }, select);
}

// selects or deselects the rows that (match), and leaves the others
void Panel::SelectRows(const std::function<bool(int row)> &match, bool select)
{
  // one range for each run of rows: Qt is slow with thousands of ranges
  QItemSelection sel;
  const int nCols = _model->columnCount();
  const int numRows = _model->rowCount();
  int first = -1;
  for (int row = _model->NumParentRows(); row <= numRows; row++)
  {
    const bool matches = row < numRows && match(row);
    if (matches && first < 0)
      first = row;
    else if (!matches && first >= 0)
    {
      sel.select(_model->index(first, 0), _model->index(row - 1, nCols - 1));
      first = -1;
    }
  }
  _selection->select(sel, select ? QItemSelectionModel::Select : QItemSelectionModel::Deselect);
}

// the folders if a folder has the focus, else the files with its extension
void Panel::SelectByType(bool select)
{
  const QModelIndex cur = _selection->currentIndex();
  if (!cur.isValid() || _model->IsParentRow(cur.row()))
    return;
  const auto extension = [](const UString &name) {
    const int dot = name.ReverseFind_Dot();
    return dot < 0 ? UString() : UString(name.Ptr((unsigned)dot));
  };
  const bool isFolder = _model->IsFolder(cur.row());
  const UString ext = extension(_model->ItemName(cur.row()));
  SelectRows([&](int row) {
    return _model->IsFolder(row) == isFolder
        && (isFolder || CompareFileNames(extension(_model->ItemName(row)), ext) == 0);
  }, select);
}

// upstream CPanel::EditCopy
void Panel::CopyNames()
{
  QModelIndexList rows = OperatedRows();
  std::sort(rows.begin(), rows.end());
  QStringList names;
  for (const QModelIndex &i : rows)
    names << ToQ(_model->ItemName(i.row()));
  if (!names.isEmpty())
    QGuiApplication::clipboard()->setText(names.join(QLatin1Char('\n')));
}

void Panel::SelectByName(const QString &name)
{
  const int row = _model->RowOfRelPath(ToU(name));
  if (row < 0)
    return;
  const QModelIndex i = _model->index(row, 0);
  _selection->setCurrentIndex(i, _altSelection ? QItemSelectionModel::SelectionFlags(QItemSelectionModel::NoUpdate)
      : QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  SetCursorSelected(true);
  CurrentView()->scrollTo(i);
}

// ---------- alternative selection mode (upstream's _mySelectMode) ----------

// The cursor moves without selecting. Insert, Ctrl+click, Shift+click and
// Shift with the arrows select; the commands are for the selected items, or
// for the cursor's if there are none.

void Panel::SetAltSelection(bool on)
{
  if (_altSelection == on)
    return;
  const QModelIndex cur = _selection->currentIndex();
  const bool onlyCursor = cur.isValid() && OperatedRows() == QModelIndexList{ _model->index(cur.row(), 0) };
  _altSelection = on;
  _markDefined = false;
  if (on)
  {
    _cursorSelected = cur.isValid() && _selection->isSelected(cur);
    if (onlyCursor)
      _selection->clearSelection();
  }
  else if (onlyCursor)
    _selection->select(cur, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  UpdateCursor();
}

bool Panel::IsAltCursor(int row) const
{
  return _altSelection && _cursorSelected && _selection->currentIndex().row() == row;
}

bool Panel::IsAltMarked(int row) const
{
  return _altSelection && _selection->isSelected(_model->index(row, 0));
}

// upstream's RGB(255, 192, 192), or as much of it on a dark background
QColor Panel::AltMarkColor(const QPalette &palette) const
{
  const QColor base = palette.color(QPalette::Base);
  return base.lightness() > 127 ? QColor(255, 192, 192)
      : QColor((base.red() * 2 + 200) / 3, (base.green() * 2 + 40) / 3, (base.blue() * 2 + 40) / 3);
}

QBrush Panel::AltRowBrush(int row, const QPalette &palette) const
{
  if (IsAltCursor(row))
    return palette.brush(CurrentView()->hasFocus() ? QPalette::Active : QPalette::Inactive, QPalette::Highlight);
  return IsAltMarked(row) ? QBrush(AltMarkColor(palette)) : QBrush();
}

// false: the cursor is only where the keys start from, as the first item in a
// new folder or the one after a deleted one
void Panel::SetCursorSelected(bool on)
{
  _cursorSelected = on;
  UpdateCursor();
}

void Panel::UpdateCursor()
{
  // the views repaint only the cell, not the row
  if (_altSelection)
    CurrentView()->viewport()->update();
  UpdateStatus();
}

void Panel::MarkRows(int row1, int row2, QItemSelectionModel::SelectionFlags command)
{
  const int first = qMax(qMin(row1, row2), _model->NumParentRows());
  const int last = qMax(row1, row2);
  QItemSelection sel;
  if (first <= last)
    sel.select(_model->index(first, 0), _model->index(last, _model->columnCount() - 1));
  _selection->select(sel, command);
}

// upstream OnLeftClick
void Panel::AltClick(int row, Qt::KeyboardModifiers mods)
{
  if (mods & Qt::ShiftModifier)
  {
    MarkRows(_markStart.isValid() ? _markStart.row() : 0, row, QItemSelectionModel::ClearAndSelect);
    return;
  }
  _markStart = _model->index(row, 0);
  if (mods & Qt::ControlModifier)
    MarkRows(row, row, QItemSelectionModel::Toggle);
}

// upstream OnArrowWithShift and OnShiftSelectMessage: after a key that may
// have moved the cursor (from)
void Panel::AltCursorKey(const QModelIndex &from, const QKeyEvent *e)
{
  const QModelIndex cur = _selection->currentIndex();
  switch (e->key())
  {
    case Qt::Key_Shift:
      if (!e->isAutoRepeat())
        _markDefined = false;
      return;
    case Qt::Key_Space:
      if (e->modifiers() & Qt::ControlModifier)
        MarkRows(cur.row(), cur.row(), QItemSelectionModel::Toggle);
      return;
    case Qt::Key_Up: case Qt::Key_Down: case Qt::Key_Left: case Qt::Key_Right:
    case Qt::Key_Home: case Qt::Key_End: case Qt::Key_PageUp: case Qt::Key_PageDown:
      break;
    default:
      return;
  }
  SetCursorSelected(cur.isValid());
  if (!(e->modifiers() & Qt::ShiftModifier) || !from.isValid() || !cur.isValid())
    return;
  // the first item decides whether they get selected or deselected
  if (!_markDefined)
    _markSelect = _model->IsParentRow(from.row()) || !_selection->isSelected(from);
  _markDefined = true;
  MarkRows(from.row(), cur.row(), _markSelect ? QItemSelectionModel::Select : QItemSelectionModel::Deselect);
}

// ---------- drag out (upstream PanelDrag.cpp) ----------

static unsigned ItemsStamp(IFolderFolder *folder)
{
  const CAgentFolder *f = AgentFolderOf(folder);
  return f ? f->_agentSpec->Z7Qt_ItemsStamp : 0;
}

static mode_t Umask()
{
  static const mode_t m = []() { const mode_t v = umask(0); umask(v); return v; }();
  return m;
}

// an item's properties, but not its path
static DragFolder::Item GetDragItem(IFolderFolder *folder, UInt32 index)
{
  DragFolder::Item item;
  NCOM::CPropVariant prop;
  if (folder->GetProperty(index, kpidIsDir, &prop) == S_OK && prop.vt == VT_BOOL)
    item.isDir = prop.boolVal != VARIANT_FALSE;
  prop.Clear();
  if (folder->GetProperty(index, kpidSize, &prop) == S_OK)
  {
    UInt64 size = 0;
    item.sizeKnown = ConvertPropVariantToUInt64(prop, size);
    item.size = size;
  }
  prop.Clear();
  if (folder->GetProperty(index, kpidMTime, &prop) == S_OK && prop.vt == VT_FILETIME)
  {
    UInt32 quantums = 0;
    item.mtime = NTime::FileTime_To_UnixTime64_and_Quantums(prop.filetime, quantums);
    item.mtimeNs = (long)quantums * 100;
  }
  UInt32 mode = 0;
  prop.Clear();
  if (folder->GetProperty(index, kpidAttrib, &prop) == S_OK && prop.vt == VT_UI4
      && (prop.ulVal & FILE_ATTRIBUTE_UNIX_EXTENSION) != 0)
    mode = prop.ulVal >> 16;
  prop.Clear();
  if (mode == 0 && folder->GetProperty(index, kpidPosixAttrib, &prop) == S_OK && prop.vt == VT_UI4)
    mode = prop.ulVal;
  item.mode = (mode_t)(mode & 0777) & ~Umask();
  prop.Clear();
  if (folder->GetProperty(index, kpidSymLink, &prop) == S_OK && prop.vt == VT_BSTR && prop.bstrVal[0] != 0)
    item.link = QFile::encodeName(ToQ(UString(prop.bstrVal))).toStdString();
  item.isLink = !item.link.empty() || (mode & S_IFMT) == S_IFLNK;
  return item;
}

// Lists the dragged items with everything in the folders among them. False if
// some need what only the extraction to a real folder does: other names than
// in the archive, hard links, special files or links that lead out.
static bool ListDrag(IFolderFolder *root, const CRecordVector<UInt32> &indices,
    std::vector<DragFolder::Item> &items, CDragItems &drag)
{
  struct CDir { CMyComPtr<IFolderFolder> Folder; std::string Prefix; };
  std::deque<CDir> dirs;
  std::unordered_set<std::string> paths;
  dirs.push_back({root, std::string()});
  for (bool isRoot = true; !dirs.empty(); isRoot = false)
  {
    const CDir dir = dirs.front();
    dirs.pop_front();
    UInt32 num = indices.Size();
    if (!isRoot && (dir.Folder->LoadItems() != S_OK || dir.Folder->GetNumberOfItems(&num) != S_OK))
      return false;
    for (UInt32 i = 0; i < num; i++)
    {
      const UInt32 index = isRoot ? indices[i] : i;
      NCOM::CPropVariant prop;
      if (dir.Folder->GetProperty(index, kpidName, &prop) != S_OK || prop.vt != VT_BSTR)
        return false;
      const UString name = prop.bstrVal;
      if (name.IsEmpty() || name != Get_Correct_FsFile_Name(name) || name.Find(L'/') >= 0)
        return false;
      DragFolder::Item item = GetDragItem(dir.Folder, index);
      item.path = dir.Prefix + QFile::encodeName(ToQ(name)).toStdString();
      if (!paths.insert(item.path).second)
        return false;
      prop.Clear();
      if (dir.Folder->GetProperty(index, kpidHardLink, &prop) == S_OK && prop.vt == VT_BSTR && prop.bstrVal[0] != 0)
        return false;
      UInt32 type = 0;
      prop.Clear();
      if (dir.Folder->GetProperty(index, kpidAttrib, &prop) == S_OK && prop.vt == VT_UI4
          && (prop.ulVal & FILE_ATTRIBUTE_UNIX_EXTENSION) != 0)
        type = (prop.ulVal >> 16) & S_IFMT;
      prop.Clear();
      if (type == 0 && dir.Folder->GetProperty(index, kpidPosixAttrib, &prop) == S_OK && prop.vt == VT_UI4)
        type = prop.ulVal & S_IFMT;
      if (type != 0 && type != S_IFREG && type != S_IFDIR && type != S_IFLNK)
        return false;
      // in some formats a link's target is its content
      item.isLink = type == S_IFLNK || !item.link.empty();
      if (item.isLink && (item.isDir || (!item.link.empty() && DragFolder::LeadsOut(item.path, item.link))))
        return false;
      if (item.isDir)
      {
        CDir sub;
        if (dir.Folder->BindToFolder(index, &sub.Folder) != S_OK || !sub.Folder)
          return false;
        sub.Prefix = item.path + '/';
        dirs.push_back(sub);
      }
      const CAgentFolder *f = AgentFolderOf(dir.Folder);
      item.order = item.isDir || !f ? ~0u : (unsigned)f->GetRealIndex(index);
      items.push_back(item);
      CDragItems::CRef ref;
      ref.Folder = dir.Folder;
      ref.Index = index;
      drag.Refs.push_back(ref);
    }
  }

  // can each file be extracted by itself?
  int numFiles = 0, first = -1;
  for (size_t i = 0; i < items.size(); i++)
    if (!items[i].isDir && (!items[i].isLink || items[i].link.empty()) && numFiles++ == 0)
      first = (int)i;
  if (numFiles <= 1)
    return true;
  if (const CAgentFolder *f = AgentFolderOf(root))
  {
    const UString &type = f->_agentSpec->ArchiveType;
    if (type.IsEqualTo_Ascii_NoCase("zip"))
      return true;
    if (type.IsEqualTo_Ascii_NoCase("7z") || type.IsPrefixedBy_Ascii_NoCase("rar"))
    {
      NCOM::CPropVariant prop;
      drag.OneGo = f->_agentSpec->GetArchive()->GetArchiveProperty(kpidSolid, &prop) != S_OK
          || prop.vt != VT_BOOL || prop.boolVal != VARIANT_FALSE;
      return true;
    }
  }
  const CDragItems::CRef &ref = drag.Refs[(size_t)first];
  CMyComPtr<IInArchiveGetStream> getStream;
  ref.Folder.QueryInterface(IID_IInArchiveGetStream, &getStream);
  CMyComPtr<ISequentialInStream> stream;
  drag.OneGo = !getStream || getStream->GetStream(ref.Index, &stream) != S_OK || !stream;
  return true;
}

QMimeData *Panel::CreateDragData()
{
  _drag.reset();
  CRecordVector<UInt32> indices;
  Get_ItemIndices_Operated(indices);
  if (indices.IsEmpty())
    return nullptr;
  RemoveItemsInFolders(indices);

  auto *mime = new QMimeData;
  const auto setUrls = [mime](const QList<QUrl> &urls) {
    mime->setUrls(urls);
    // GNOME/KDE file managers understand this for copy vs. move
    mime->setData(QStringLiteral("x-special/gnome-copied-files"),
        QByteArray("copy\n") + QUrl::toStringList(urls, QUrl::FullyEncoded).join(QLatin1Char('\n')).toUtf8());
  };
  QList<QUrl> urls;
  if (_parentFolders.isEmpty() && IsFSFolder())
  {
    FOR_VECTOR (i, indices)
      urls << QUrl::fromLocalFile(ToQ(GetFsPath() + GetItemRelPath(indices[i])));
    setUrls(urls);
    return mime;
  }

  // in the archive's order: that's how it's fastest to read them
  if (const CAgentFolder *f = AgentFolderOf(_folder))
  {
    std::vector<UInt32> sorted(indices.ConstData(), indices.ConstData() + indices.Size());
    std::stable_sort(sorted.begin(), sorted.end(), [f](UInt32 a, UInt32 b)
        { return (unsigned)f->GetRealIndex(a) < (unsigned)f->GetRealIndex(b); });
    indices.Clear();
    for (const UInt32 i : sorted)
      indices.Add(i);
  }

  // Like 7zFM, nothing is extracted yet: only where the items will go.
  auto drag = std::make_shared<CDragOut>();
  drag->Temp = CreateTempDir();
  if (!drag->Temp)
  {
    delete mime;
    return nullptr;
  }
  drag->Indices = indices;
  drag->Folder = _folder;
  drag->Stamp = ItemsStamp(_folder);
  drag->IsFlat = _flatMode;
  drag->Archive = ToQ(CurrentFolderPrefix());
  if (drag->Archive.size() > 1 && drag->Archive.endsWith(QLatin1Char('/')))
    drag->Archive.chop(1);
  if (!_parentFolders.isEmpty())
  {
    drag->UsePassword = _parentFolders.back().UsePassword;
    drag->Password = _parentFolders.back().Password;
  }
  std::vector<DragFolder::Item> items;
  FOR_VECTOR (i, indices)
  {
    // as upstream: "." and ".." (a crafted archive's folder names) become "_",
    // or the path would name the temp folder's parent
    const QString name = ToQ(Get_Correct_FsFile_Name(GetItemName(indices[i])));
    items.push_back(GetDragItem(_folder, indices[i]));
    items.back().path = QFile::encodeName(name).toStdString();
    drag->Files << drag->Temp->path() + QLatin1Char('/') + name;
  }
  _drag = drag;
  _externalTemps.append(drag->Temp);  // the drop target may copy lazily

  const QPointer<Panel> self(this);
  const QString folder = DragFolder::Add(items, drag->Temp->path(), [self, drag](int id) {
    if (self)
      self->AddDragJob({drag, QString()});
    else
      DragFolder::SetFiles(id, false);
  }, drag->FolderId);
  if (!folder.isEmpty())
  {
    for (const DragFolder::Item &item : items)
      urls << QUrl::fromLocalFile(folder + QLatin1Char('/') + QFile::decodeName(item.path.c_str()));
    setUrls(urls);
  }
  // KDE's targets (Dolphin, the Plasma desktop) call us to extract to the
  // destination, instead of copying the files
  if (!_dndExtract)
  {
    _dndExtract = new DndExtract(this);
    connect(_dndExtract, &DndExtract::ExtractRequested, this,
        [this](const QString &dest) { AddDragJob({_drag, dest}); }, Qt::QueuedConnection);
  }
  if (_dndExtract->IsRegistered())
  {
    mime->setData(QLatin1String(DndExtract::ServiceMimeType()), _dndExtract->Service().toUtf8());
    mime->setData(QLatin1String(DndExtract::PathMimeType()), _dndExtract->Path().toUtf8());
  }
  return mime;
}

void Panel::DragWasDropped()
{
  if (_drag)
    DragFolder::SetCopied(_drag->FolderId);
}

QString Panel::CopiedArchive() const
{
  return _drag && DragFolder::IsCopying(_drag->FolderId) ? _drag->Archive : QString();
}

void Panel::StopDrags()
{
  _dragJobs.clear();
  if (_dragSync)
    _dragSync->Set_Stopped(true);
}

void Panel::StartDrag(bool right)
{
  QMimeData *mime = CreateDragData();
  if (!mime)
    return;
  auto *drag = new QDrag(this);
  drag->setMimeData(mime);
  const int focused = FocusedRealIndex();
  if (focused >= 0)
  {
    const QModelIndex i = _model->index(_selection->currentIndex().row(), 0);
    drag->setPixmap(i.data(Qt::DecorationRole).value<QIcon>().pixmap(32, 32));
  }
  _inDrag = true;
  SetDragSource(this, right);
  const Qt::DropAction action = drag->exec(Qt::CopyAction, Qt::CopyAction);
  SetDragSource(nullptr, false);
  _inDrag = false;
  if (action != Qt::IgnoreAction)
    DragWasDropped();
  RunDragJobs();
}

void Panel::AddDragJob(const CDragJob &job)
{
  if (job.Drag)
  {
    _dragJobs << job;
    if (!job.Dest.isEmpty())
      DragFolder::SetDirect(job.Drag->FolderId);
  }
  RunDragJobs();
}

// One at a time: two would read the archive at once.
void Panel::RunDragJobs()
{
  if (_dragJobRunning)
    return;
  const QPointer<Panel> self(this);
  for (int i = 0; i < _dragJobs.size();)
  {
    // The copy to a destination runs a progress loop: not inside the drag's
    // own loop. But a program may read the dragged files before it lets the
    // drag end, so these can't wait.
    if (_inDrag && !_dragJobs[i].Dest.isEmpty())
    {
      i++;
      continue;
    }
    const CDragJob job = _dragJobs.takeAt(i);
    _dragJobRunning = true;
    if (job.Dest.isEmpty())
      ServeDrag(*job.Drag);
    else
      CopyDragTo(*job.Drag, job.Dest);
    if (!self)
      return;
    _dragJobRunning = false;
    i = 0;
  }
}

QStringList Panel::ExtractDraggedItems()
{
  const std::shared_ptr<CDragOut> drag = _drag;
  if (!drag || _dragJobRunning)
    return QStringList();
  const QPointer<Panel> self(this);
  _dragJobRunning = true;
  const bool ok = ExtractDragToTemp(*drag);
  if (!self)
    return QStringList();
  _dragJobRunning = false;
  RunDragJobs();
  return ok ? drag->Files : QStringList();
}

bool Panel::ExtractDrag(CDragOut &drag, CCopyToOptions &options)
{
  // the archive may have been closed or changed since
  CMyComPtr<IFolderOperations> ops;
  if (drag.Folder && drag.Stamp == ItemsStamp(drag.Folder))
    drag.Folder.QueryInterface(IID_IFolderOperations, &ops);
  if (!ops)
    return false;
  options.folderOperations = ops;
  options.sync = &_dragSync;
  options.folder = ToU(drag.Temp->path());
  NName::NormalizeDirPathPrefix(options.folder);
  options.showErrorMessages = true;
  // the window would take the focus, which closes a menu that the target
  // shows on the drop (PCManFM-Qt)
  options.waitMode = true;
  UStringVector messages;
  const HRESULT res = CopyTo(options, drag.Indices, &messages, drag.UsePassword, drag.Password);
  if (res != S_OK)
    return false;
  if (drag.Folder == _folder && !_parentFolders.isEmpty())
  {
    _parentFolders.back().UsePassword = drag.UsePassword;
    _parentFolders.back().Password = drag.Password;
  }
  return options.drag || messages.IsEmpty();
}

bool Panel::ExtractDragToTemp(CDragOut &drag)
{
  if (!drag.Extracted)
  {
    CCopyToOptions options;
    drag.Extracted = ExtractDrag(drag, options);
  }
  return drag.Extracted;
}

// A program reads the files in the DragFolder
void Panel::ServeDrag(CDragOut &drag)
{
  const int id = drag.FolderId;
  if (!DragFolder::HasItems(id))
  {
    std::vector<DragFolder::Item> items;
    drag.Items = std::make_unique<CDragItems>();
    drag.Items->Id = id;
    if (drag.Extracted || !drag.Folder || drag.Stamp != ItemsStamp(drag.Folder) || drag.IsFlat
        || !ListDrag(drag.Folder, drag.Indices, items, *drag.Items))
    {
      drag.Items.reset();
      DragFolder::SetFiles(id, ExtractDragToTemp(drag));
      return;
    }
    DragFolder::SetItems(id, items);
  }
  CCopyToOptions options;
  options.streamMode = true;
  options.drag = drag.Items.get();
  DragFolder::JobEnded(id, ExtractDrag(drag, options));
}

void Panel::CopyDragTo(const CDragOut &drag, const QString &dest)
{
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
  if (drag.Extracted)
  {
    // already extracted for another target: copy those
    CRecordVector<UInt32> none;
    UStringVector files;
    for (const QString &f : drag.Files)
      files.Add(ToU(f));
    CopyTo(options, none, NULL, usePassword, password, &files);
    return;
  }
  // extract straight to the destination, as 7zFM does on a drop
  if (drag.Folder != _folder)
    return;
  if (!_parentFolders.isEmpty())
  {
    usePassword = _parentFolders.back().UsePassword;
    password = _parentFolders.back().Password;
  }
  UStringVector messages;
  if (CopyTo(options, drag.Indices, &messages, usePassword, password) == S_OK
      && !_parentFolders.isEmpty())
  {
    _parentFolders.back().UsePassword = usePassword;
    _parentFolders.back().Password = password;
  }
}

// ---------- properties ----------

void Panel::Properties(bool useFocused)
{
  if (!_folder)
    return;
  CRecordVector<UInt32> indices;
  if (useFocused)
    Get_ItemIndices_OperatedOrFocused(indices);
  else
    Get_ItemIndices_Operated(indices);
  CPropList list;
  GetFolderProperties(_folder, indices, list);
  // a nested archive is where it was opened from, not in its temp file
  for (const CFolderLink &link : _parentFolders)
    if (link.NeedDelete)
      FOR_VECTOR (i, list.Values)
        if (list.Values[i] == fs2us(link.FilePath))
          list.Values[i] = link.VirtualPath;
  ShowPropertiesDialog(this, ToQ(LangString(IDS_PROPERTIES)), list);
}

// ---------- status ----------

// upstream CPanel::Refresh_StatusBar: how many items are selected and their
// size, then the focused item's size and time
void Panel::UpdateStatus()
{
  // (an operation's end refreshes the list, and so this)
  if (!_status[3] || FolderAccess_IsBlocked())
    return;
  UInt64 size = 0;
  UInt32 numSelected = 0;
  for (const QModelIndex &i : OperatedRows())
  {
    size += _model->ItemSize(i.row());
    numSelected++;
  }
  const UString num = NumberToString((UInt32)(_model->rowCount() - _model->NumParentRows()));
  QString texts[4];
  if (numSelected == 0)
    texts[0] = UiFormat(IDS_Z7QT_N_OBJECTS, ToQ(num));
  else
  {
    texts[0] = ToQ(MyFormatNew(LangString(IDS_N_SELECTED_ITEMS), NumberToString(numSelected) + L" / " + num));
    texts[1] = ToQ(ConvertSizeToString(size));
    const QModelIndex focused = _selection->currentIndex();
    if (focused.isValid() && !_model->IsParentRow(focused.row()))
    {
      texts[2] = ToQ(ConvertSizeToString(_model->ItemSize(focused.row())));
      texts[3] = ToQ(_model->ItemModifiedTime(focused.row()));
    }
  }
  for (unsigned i = 0; i < 4; i++)
    _status[i]->setText(texts[i]);
}

// ---------- keys (PanelKey.cpp) ----------

// 0..9 for a key of the digits' row, else -1
static int DigitOfKey(const QKeyEvent *ke)
{
  if (ke->modifiers() & Qt::KeypadModifier)
    return -1;
  // the key itself, whatever it types with Shift or in the user's layout:
  // these are its X11 key codes, which Wayland's are made to match
  const quint32 code = ke->nativeScanCode();
  if (code >= 10 && code <= 19)
    return (int)(code - 9) % 10;
  return ke->key() >= Qt::Key_0 && ke->key() <= Qt::Key_9 ? ke->key() - Qt::Key_0 : -1;
}

bool Panel::eventFilter(QObject *obj, QEvent *ev)
{
  if ((ev->type() != QEvent::KeyPress && ev->type() != QEvent::KeyRelease && ev->type() != QEvent::ShortcutOverride)
      || (obj != _details && obj != _list))
    return QWidget::eventFilter(obj, ev);
  auto *ke = static_cast<QKeyEvent *>(ev);

  // Right Ctrl, as upstream, with a digit: a favorite. With the left one
  // some digits are the View menu's.
  static bool rightCtrl = false;
  if (ke->key() == Qt::Key_Control && ev->type() != QEvent::ShortcutOverride)
    rightCtrl = ev->type() == QEvent::KeyPress && ke->nativeVirtualKey() == 0xffe4;  // XKB_KEY_Control_R
  const int digit = rightCtrl && (ke->modifiers() & Qt::ControlModifier) ? DigitOfKey(ke) : -1;
  if (digit >= 0 && ev->type() != QEvent::KeyRelease)
  {
    if (ev->type() == QEvent::ShortcutOverride)
      ke->accept();  // not the menu's, so it comes as a key press
    else
      emit FavoriteRequested(digit, (ke->modifiers() & Qt::ShiftModifier) != 0);
    return true;
  }
  if (ev->type() != QEvent::KeyPress)
    return QWidget::eventFilter(obj, ev);

  const Qt::KeyboardModifiers mods = ke->modifiers() & ~Qt::KeypadModifier;
  const bool ctrl = mods & Qt::ControlModifier;
  const bool alt = mods & Qt::AltModifier;
  const bool shift = mods & Qt::ShiftModifier;
  const bool keypad = ke->modifiers() & Qt::KeypadModifier;
  const auto SelectWithKey = [this, alt, shift](bool select) {
    if (alt)
      SelectByType(select);
    else if (shift)
      SelectAll(select);
    else
      SelectByMask(select);
  };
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
      if (keypad) { SelectWithKey(true); return true; }
      break;
    case Qt::Key_Minus:
      if (keypad) { SelectWithKey(false); return true; }
      break;
    case Qt::Key_Asterisk:
      if (keypad) { InvertSelection(); return true; }
      break;
    case Qt::Key_F10:
      if (shift && !ctrl && !alt)
      {
        ShowItemMenu(nullptr);
        return true;
      }
      break;
    case Qt::Key_C:
      if (ctrl && !shift && !alt)
      {
        CopyNames();
        return true;
      }
      break;
    case Qt::Key_Insert:
    {
      if (ctrl && !shift && !alt)
      {
        CopyNames();
        return true;
      }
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
