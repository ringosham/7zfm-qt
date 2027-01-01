// MainWindow.cpp

#include "MainWindow.h"

#include "C/7zVersion.h"
#include "Common/Common.h"
#include "Windows/PropVariantConv.h"
#include "Windows/TimeUtils.h"
#include "7zip/PropID.h"
#include "7zip/UI/FileManager/LangUtils.h"
#include "7zip/UI/FileManager/RegistryUtils.h"
#include "7zip/UI/FileManager/ProgressDialog2Res.h"
#include "7zip/UI/FileManager/PropertyNameRes.h"
#include "7zip/UI/FileManager/resource.h"
#include "7zip/UI/FileManager/HelpUtils.h"
#include "7zip/UI/FileManager/ViewSettings.h"
#include "7zip/UI/GUI/ExtractRes.h"

#include "Panel.h"
#include "ShellCommand.h"
#include "DesktopLaunch.h"
#include "DragFolder.h"
#include "ProgressDialog.h"

bool OptionsDialog(bool &langWasChanged);
#include "QtConv.h"
#include "HistoryDialog.h"
#include "TempFilesDialog.h"
#include "UiLang.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDropEvent>
#include <QMenuBar>
#include <QRegularExpression>
#include <QMessageBox>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QDir>
#include <QTimer>
#include <QStyle>
#include <QToolBar>

// Menu text from upstream's resources, with Windows' "\tShortcut" removed
// (Qt shows the shortcut itself).
static QString M(UInt32 id, const char *fallback = "")
{
  const UString s = LangString(id);
  QString q = s.IsEmpty() ? QString::fromLatin1(fallback) : ToQ(s);
  const int tab = q.indexOf(QLatin1Char('\t'));
  if (tab >= 0)
    q.truncate(tab);
  return q;
}

// "Open Inside *", "Open Inside #" and "Benchmark 2" aren't in the language
// files: as upstream's MyLoadMenu, the base command's text without its
// mnemonic, plus the suffix. 7zfm-qt: a "(&I)" mnemonic, as CJK languages
// write it, goes whole, not leaving "(I)" before the suffix
static QString MSuffixed(UInt32 baseId, const char *suffix)
{
  QString q = M(baseId);
  q.remove(QRegularExpression(QStringLiteral("\\s*\\(&[^)]\\)")));
  q.remove(QLatin1Char('&'));
  return q + QLatin1String(suffix);
}

// upstream IDs with no macro in the headers included here
static const UInt32 kLang_Exit = 557;           // IDM_EXIT (commented out in resource.h)
static const UInt32 kLang_ExtractFiles = 2323;  // Explorer's IDS_CONTEXT_EXTRACT
static const UInt32 kLang_AddToArchive = 2324;  // Explorer's IDS_CONTEXT_COMPRESS
static const UInt32 kLang_TestArchive = 2325;   // Explorer's IDS_CONTEXT_TEST
static const UInt32 kLang_AboutTitle = 2900;    // IDD_ABOUT

static QIcon ThemeIcon(const char *name)
{
  return QIcon::fromTheme(QString::fromLatin1(name));
}

MainWindow::MainWindow()
{
  setWindowTitle(QStringLiteral("7-Zip"));
  {
    QIcon icon;
    for (const char *f : { ":/icons/16.png", ":/icons/32.png", ":/icons/48.png", ":/icons/7zfm-qt.svg" })
      icon.addFile(QString::fromLatin1(f));
    setWindowIcon(icon);
    QApplication::setWindowIcon(icon);
  }
  setAcceptDrops(true);
  _splitter = new QSplitter(Qt::Horizontal, this);
  _splitter->setChildrenCollapsible(false);
  for (unsigned i = 0; i < 2; i++)
  {
    _panels[i] = new Panel(_splitter);
    _splitter->addWidget(_panels[i]);
  }
  setCentralWidget(_splitter);

  QSettings s;
  // upstream CWindowInfo numPanels / currentPanel (default: one panel)
  _numPanels = s.value(QStringLiteral("MainWindow/NumPanels"), 1).toUInt() == 2 ? 2 : 1;
  _lastFocused = s.value(QStringLiteral("MainWindow/CurrentPanel"), 0).toUInt() == 1 ? 1 : 0;

  CreateMenus();
  CreateToolBar();

  for (unsigned i = 0; i < 2; i++)
  {
    Panel *panel = _panels[i];
    // upstream CPanelCallbackImp
    connect(panel, &Panel::FolderChanged, this, [this, i](const QString &path) {
      _panels[1 - i]->AddHistoryItem(path);
      if (i == _lastFocused)
      {
        UpdateTitle(path);
        UpdateFlatAction();
      }
    });
    connect(panel, &Panel::TabPressed, this, [this, i]() {
      if (_numPanels != 1)
        _panels[1 - i]->FocusList();
    });
    connect(panel, &Panel::SetSameFolderRequested, this, [this, i]() {
      // upstream CApp::OnSetSameFolder
      if (_numPanels <= 1)
        return;
      _panels[1 - i]->BindToPathAndRefresh(_panels[i]->CurrentFolderPrefix());
    });
    connect(panel, &Panel::SetSubFolderRequested, this, [this, i]() {
      if (_numPanels <= 1)
        return;
      _panels[i]->OpenSubFolderIn(*_panels[1 - i]);
    });
    connect(panel, &Panel::ItemMenuRequested, this, [this, i](const QPoint &pos) { ShowItemMenu(i, pos); });
    connect(panel, &Panel::FavoriteRequested, this, [this](int index, bool set) {
      if (set)
      {
        SetFavorite(index);
        return;
      }
      UStringVector f;
      ReadFastFolders(f);
      if ((unsigned)index < f.Size())
        OpenFavorite(ToQ(f[(unsigned)index]));
    });
    connect(panel, &Panel::CopyRequested, this, [this, i]() { CopyFrom(i, false, false); });
  }
  // upstream CPanelCallbackImp::SetFocusToPath
  for (unsigned i = 0; i < 2; i++)
    connect(new QShortcut(QKeySequence(Qt::ALT | (i == 0 ? Qt::Key_F1 : Qt::Key_F2)), this), &QShortcut::activated,
        this, [this, i]() { _panels[_numPanels == 1 ? _lastFocused : i]->ShowAddressList(); });
  // upstream PanelWasFocused
  connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
    for (unsigned i = 0; i < 2; i++)
      if (now && _panels[i]->isAncestorOf(now))
        SetFocusedPanel(i);
  });

  if (!restoreGeometry(s.value(QStringLiteral("MainWindow/Geometry")).toByteArray()))
    resize(1000, 650);
  if (!_splitter->restoreState(s.value(QStringLiteral("MainWindow/Splitter")).toByteArray()))
    _splitter->setSizes({ 1, 1 });
  {
    UStringVector folders;
    ReadFolderHistory(folders);
    QStringList l;
    FOR_VECTOR (i, folders)
      l << ToQ(folders[i]);
    CListMode listMode;
    listMode.Read();
    for (unsigned i = 0; i < 2; i++)
    {
      _panels[i]->SetHistory(l);
      _panels[i]->SetViewMode(listMode.Panels[i] <= 3 ? (int)listMode.Panels[i] : 3);
      _panels[i]->SetFlatModeForArc(ReadFlatView(i));
    }
  }
  _panels[1 - _lastFocused]->setVisible(_numPanels > 1);
  SyncViewChecks();
}

void MainWindow::SyncViewChecks()
{
  _twoPanelsAction->setChecked(_numPanels > 1);
  _viewActions[GetPanel()->ViewMode()]->setChecked(true);
  UpdateFlatAction();
}

// The panel has one mode for archives and one for file-system folders; the
// list of drives has no flat view.
void MainWindow::UpdateFlatAction()
{
  _flatAction->setChecked(GetPanel()->FlatMode());
  _flatAction->setEnabled(GetPanel()->CanFlat());
}

void MainWindow::BindPanelToSavedPath(unsigned index)
{
  // upstream CApp::CreateOnePanel with an empty path
  UString path;
  if (!ReadPanelPath(index, path) || path.IsEmpty())
    path = ToU(QDir::homePath() + QLatin1Char('/'));
  _panelBound[index] = true;
  _panels[index]->BindToStartPath(path);
}

void MainWindow::OpenStartPaths(const QString &start, const QString &arcFormat)
{
  // binding a panel can move the keyboard focus (and so _lastFocused) for
  // a moment, e.g. while its list is rebuilt
  const unsigned focused = _lastFocused;
  for (unsigned i = 0; i < 2; i++)
  {
    if (i != focused && _numPanels == 1)
      continue;  // bound when it is shown (F9)
    if (i == focused && !start.isEmpty())
    {
      _panelBound[i] = true;
      _panels[i]->BindToStartPath(ToU(start), ToU(arcFormat));
    }
    else
      BindPanelToSavedPath(i);
  }
  _panels[focused]->FocusList();
  SetFocusedPanel(focused);
}

void MainWindow::SwitchOnOffOnePanel()
{
  // upstream CApp::SwitchOnOffOnePanel
  const unsigned focused = _lastFocused;
  const unsigned other = 1 - focused;
  if (_numPanels == 1)
  {
    _numPanels++;
    _panels[other]->show();
    if (!_panelBound[other])
      BindPanelToSavedPath(other);
  }
  else
  {
    _numPanels--;
    _panels[other]->hide();
  }
  _twoPanelsAction->setChecked(_numPanels > 1);
  _panels[focused]->FocusList();
  SetFocusedPanel(focused);
}

void MainWindow::SetFocusedPanel(unsigned index)
{
  if (index == _lastFocused)
    return;
  _lastFocused = index;
  _viewActions[GetPanel()->ViewMode()]->setChecked(true);
  UpdateFlatAction();
  UpdateTitle(ToQ(GetPanel()->CurrentFolderPrefix()));
}

void MainWindow::OnCopy(bool move, bool copyToSame)
{
  CopyFrom(_lastFocused, move, copyToSame);
}

void MainWindow::CopyFrom(unsigned srcPanel, bool move, bool copyToSame)
{
  // upstream CApp::OnCopy: destination is the other panel when there are two
  Panel *dest = _panels[(_numPanels <= 1) ? srcPanel : 1 - srcPanel];
  _panels[srcPanel]->CopyToPanel(*dest, move, copyToSame);
}

// Nothing goes on without a window.
bool MainWindow::CanClose()
{
  const auto isBusy = [this]() {
    ProgressDialog *d = ProgressDialog::Current();
    if (!d || _panels[0]->IsExtractingDrag() || _panels[1]->IsExtractingDrag())
      return false;
    // as on Windows, where the main window is disabled then
    d->raise();
    d->activateWindow();
    return true;
  };
  if (isBusy())
    return false;
  if (!DragFolder::IsCopying())
    return true;

  // another program still copies files that were dragged to it
  QString text = ToQ(LangString(IDS_PROGRESS_EXTRACTING));
  for (const Panel *p : _panels)
    if (!p->CopiedArchive().isEmpty())
      text += QLatin1Char('\n') + p->CopiedArchive();
  text += QLatin1String("\n\n") + ToQ(LangString(IDS_PROGRESS_ASK_CANCEL));
  QMessageBox box(QMessageBox::Question, QStringLiteral("7-Zip"), text,
      QMessageBox::Yes | QMessageBox::No, this);
  box.setTextFormat(Qt::PlainText);
  box.setDefaultButton(QMessageBox::No);
  QTimer timer;
  connect(&timer, &QTimer::timeout, &box, [&box]() {
    if (!DragFolder::IsCopying())
      box.done(QMessageBox::Yes);   // it's done meanwhile
  });
  timer.start(500);
  if (box.exec() != QMessageBox::Yes || isBusy())
    return false;
  if (DragFolder::IsCopying())
  {
    DragFolder::Stop();
    for (Panel *p : _panels)
      p->StopDrags();
  }
  return true;
}

void MainWindow::dragEnterEvent(QDragEnterEvent *e)
{
  if (!Panel::HasDroppableFiles(e))
    return;
  e->setDropAction(Qt::CopyAction);
  e->accept();
}

// as upstream: into the other panel's folder, or the active panel's for files
// from another program
void MainWindow::dropEvent(QDropEvent *e)
{
  const Panel *source = Panel::DragSource();
  const unsigned index = source && _numPanels > 1 ? (source == _panels[0] ? 1 : 0) : _lastFocused;
  _panels[index]->DropForArchive(e);
}

void MainWindow::closeEvent(QCloseEvent *e)
{
  if (!CanClose())
  {
    e->ignore();
    return;
  }
  QSettings s;
  s.setValue(QStringLiteral("MainWindow/Geometry"), saveGeometry());
  s.setValue(QStringLiteral("MainWindow/Splitter"), _splitter->saveState());
  s.setValue(QStringLiteral("MainWindow/NumPanels"), _numPanels);
  s.setValue(QStringLiteral("MainWindow/CurrentPanel"), _lastFocused);
  s.remove(QStringLiteral("MainWindow/ViewMode"));  // before per-panel ListMode
  CListMode listMode;
  for (unsigned i = 0; i < 2; i++)
  {
    listMode.Panels[i] = (UInt32)_panels[i]->ViewMode();
    _panels[i]->SaveListViewInfo();
    SaveFlatView(i, _panels[i]->FlatModeForArc());
    if (_panelBound[i])
      SavePanelPath(i, _panels[i]->CurrentFolderPrefix());
  }
  listMode.Save();
  {
    UStringVector folders;
    for (const QString &p : GetPanel()->History())
      folders.Add(ToU(p));
    SaveFolderHistory(folders);
  }
  for (Panel *p : _panels)
    if (!p->WriteBackNested())
    {
      e->ignore();
      return;
    }
  if (DragFolder::WasJustUsed())
  {
    // the copy has ended, but its program may still look at the last file
    e->ignore();
    hide();
    QTimer::singleShot(2000, qApp, &QApplication::quit);
    return;
  }
  QMainWindow::closeEvent(e);
}

void MainWindow::UpdateTitle(const QString &path)
{
  setWindowTitle(path.isEmpty() ? QStringLiteral("7-Zip") : path);
}

// upstream CApp::DiffFiles: the two selected items, or the selected one and
// the other panel's: the one selected there, else the one of the same name
bool MainWindow::GetDiffPaths(QStringList &paths) const
{
  paths.clear();
  UStringVector names;
  GetPanel()->GetSelectedFsPaths(names);
  if (names.Size() == 2)
  {
    paths << ToQ(names[0]) << ToQ(names[1]);
    return true;
  }
  const Panel *other = _panels[1 - _lastFocused];
  if (names.Size() != 1 || _numPanels < 2 || !other->IsFSFolderPublic())
    return false;
  UStringVector otherNames;
  other->GetSelectedFsPaths(otherNames, false, false);
  // the same path from the folder shown, but one that isn't flat has only its
  // own items
  unsigned start = GetPanel()->GetFsPathPublic().Len();
  if (GetPanel()->FlatMode() && !other->FlatMode())
    start = (unsigned)(names[0].ReverseFind_PathSepar() + 1);
  paths << ToQ(names[0]) << ToQ(otherNames.Size() == 1 ? otherNames[0] :
      other->GetFsPathPublic() + names[0].Ptr(start));
  return true;
}

void MainWindow::DiffFiles()
{
  UString command;
  ReadRegDiff(command);
  QStringList paths;
  if (command.IsEmpty() || !GetDiffPaths(paths))
    return;
  if (!DesktopLaunch::RunCommand(ToQ(command), paths))
    QMessageBox::critical(this, QStringLiteral("7-Zip"), UiString(IDS_CANNOT_START_EDITOR));
}

// as upstream, only with a program set in Options > Editor
void MainWindow::UpdateDiffAction()
{
  UString command;
  ReadRegDiff(command);
  _diffAction->setVisible(!command.IsEmpty());
  QStringList paths;
  _diffAction->setEnabled(GetDiffPaths(paths));
}

void MainWindow::OpenInsideAction(const wchar_t *type)
{
  GetPanel()->OpenFocusedItemAsInternal(type);
}

void MainWindow::CreateMenus()
{
  // ---- File (upstream IDM_FILE) ----
  QMenu *file = _fileMenu = menuBar()->addMenu(M(IDM_FILE, "&File"));
  // the upstream ID of the last action, for ItemMenu.cpp
  const auto setId = [file](UInt32 id) { file->actions().constLast()->setData((uint)id); };
  QAction *a;
  a = file->addAction(M(IDM_OPEN, "&Open"), this, [this]() { GetPanel()->OpenSelectedItems(true); });
  setId(IDM_OPEN);
  a->setShortcutContext(Qt::WidgetShortcut);
  a = file->addAction(M(IDM_OPEN_INSIDE, "Open &Inside"), this, [this]() { OpenInsideAction(NULL); });
  setId(IDM_OPEN_INSIDE);
  a->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_PageDown));
  a->setShortcutContext(Qt::WidgetShortcut); // handled by the panel's key filter
  file->addAction(MSuffixed(IDM_OPEN_INSIDE, " *"), this, [this]() { OpenInsideAction(L"*"); });
  setId(IDM_OPEN_INSIDE_ONE);
  file->addAction(MSuffixed(IDM_OPEN_INSIDE, " #"), this, [this]() { OpenInsideAction(L"#"); });
  setId(IDM_OPEN_INSIDE_PARSER);
  a = file->addAction(M(IDM_OPEN_OUTSIDE, "Open O&utside"), this, [this]() { GetPanel()->OpenFocusedItemOutside(); });
  setId(IDM_OPEN_OUTSIDE);
  a->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_Return));
  a->setShortcutContext(Qt::WidgetShortcut);
  a = file->addAction(M(IDM_FILE_VIEW, "&View"), this, [this]() { GetPanel()->EditItem(false); });
  setId(IDM_FILE_VIEW);
  a->setShortcut(QKeySequence(Qt::Key_F3));
  a = file->addAction(M(IDM_FILE_EDIT, "&Edit"), this, [this]() { GetPanel()->EditItem(true); });
  setId(IDM_FILE_EDIT);
  a->setShortcut(QKeySequence(Qt::Key_F4));
  file->addSeparator();
  a = file->addAction(M(IDM_RENAME, "Rena&me"), this, [this]() { GetPanel()->RenameFile(); });
  setId(IDM_RENAME);
  a->setShortcut(QKeySequence(Qt::Key_F2));
  // Shift+F5 / Shift+F6: copy to the same folder under a new name (upstream PanelKey.cpp)
  a = file->addAction(M(IDM_COPY_TO, "&Copy To..."), this, [this]() {
    OnCopy(false, QApplication::keyboardModifiers() & Qt::ShiftModifier);
  });
  setId(IDM_COPY_TO);
  a->setShortcuts({ QKeySequence(Qt::Key_F5), QKeySequence(Qt::SHIFT | Qt::Key_F5) });
  a = file->addAction(M(IDM_MOVE_TO, "&Move To..."), this, [this]() {
    OnCopy(true, QApplication::keyboardModifiers() & Qt::ShiftModifier);
  });
  setId(IDM_MOVE_TO);
  a->setShortcuts({ QKeySequence(Qt::Key_F6), QKeySequence(Qt::SHIFT | Qt::Key_F6) });
  a = file->addAction(M(IDM_DELETE, "&Delete"), this, [this]() {
    GetPanel()->DeleteItems(!(QApplication::keyboardModifiers() & Qt::ShiftModifier));
  });
  setId(IDM_DELETE);
  a->setShortcuts({ QKeySequence(Qt::Key_Delete), QKeySequence(Qt::SHIFT | Qt::Key_Delete) });
  file->addSeparator();
  file->addAction(M(IDM_LINK, "&Link..."), this, [this]() { GetPanel()->Link(); });
  setId(IDM_LINK);
  file->addAction(M(IDM_SPLIT, "&Split file..."), this, [this]() { GetPanel()->Split(); });
  setId(IDM_SPLIT);
  file->addAction(M(IDM_COMBINE, "Com&bine files..."), this, [this]() { GetPanel()->Combine(); });
  setId(IDM_COMBINE);
  file->addSeparator();
  a = file->addAction(M(IDM_COMMENT, "Comme&nt..."), this, [this]() { GetPanel()->ChangeComment(); });
  setId(IDM_COMMENT);
  a->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Z));
  {
    QMenu *crc = file->addMenu(QStringLiteral("CRC"));
    static const char *const kMethods[] = { "CRC32", "CRC64", "XXH64", "MD5", "SHA1", "SHA256",
        "SHA384", "SHA512", "SHA3-256", "BLAKE2sp", "*" };
    static const char *const kNames[] = { "CRC-32", "CRC-64", "XXH64", "MD5", "SHA-1", "SHA-256",
        "SHA-384", "SHA-512", "SHA3-256", "BLAKE2sp", "*" };
    for (unsigned i = 0; i < sizeof(kMethods) / sizeof(kMethods[0]); i++)
    {
      const char *m = kMethods[i];
      crc->addAction(QString::fromLatin1(kNames[i]), this, [this, m]() { GetPanel()->CalculateCrc(m); });
    }
    crc->addSeparator();
    // upstream's Explorer menu: whether the files that a checksum file lists
    // are still the same
    QAction *test = crc->addAction(M(kLang_TestArchive, "Test archive") + QStringLiteral(" : ") + M(IDS_PROP_CHECKSUM, "Checksum"),
        this, [this]() {
      UStringVector paths;
      GetPanel()->GetSelectedFsPaths(paths);
      if (!paths.IsEmpty())
        RunOperation(QStringLiteral("--hash-test"), UStringVector(), paths);
    });
    connect(crc, &QMenu::aboutToShow, test, [this, test]() {
      const Panel::CItemMenuState st = GetPanel()->GetItemMenuState();
      test->setEnabled(st.IsFs && st.NumSelected != 0 && !st.ThereAreDirs);
    });
  }
  a = file->addAction(M(IDM_DIFF, "Di&ff"), this, [this]() { DiffFiles(); });
  _diffAction = a;
  UpdateDiffAction();
  file->addSeparator();
  a = file->addAction(M(IDM_CREATE_FOLDER, "Create Folder"), this, [this]() { GetPanel()->CreateFolder(); });
  setId(IDM_CREATE_FOLDER);
  a->setShortcut(QKeySequence(Qt::Key_F7));
  a = file->addAction(M(IDM_CREATE_FILE, "Create File"), this, [this]() { GetPanel()->CreateFile(); });
  setId(IDM_CREATE_FILE);
  a->setShortcuts({ QKeySequence(Qt::CTRL | Qt::Key_N), QKeySequence(Qt::SHIFT | Qt::Key_F4) });
  file->addSeparator();
  a = file->addAction(M(IDM_PROPERTIES, "P&roperties"), this, [this]() { GetPanel()->Properties(); });
  setId(IDM_PROPERTIES);
  a->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Return));
  file->addSeparator();
  a = _exitAction = file->addAction(M(kLang_Exit, "E&xit"), this, &QWidget::close);
  a->setShortcuts({ QKeySequence(Qt::ALT | Qt::Key_F4), QKeySequence(Qt::CTRL | Qt::Key_W) });

  // The menu greys out what can't work while it is open. A disabled action's
  // shortcut doesn't work, and by the time a key is pressed something else may
  // be selected: so they are enabled again when it closes.
  connect(file, &QMenu::aboutToShow, this, &MainWindow::UpdateFileMenu);
  connect(file, &QMenu::aboutToHide, this, [file]() {
    for (QAction *item : file->actions())
      item->setEnabled(true);
  });

  // ---- Edit ----
  QMenu *edit = menuBar()->addMenu(M(IDM_EDIT, "&Edit"));
  a = edit->addAction(M(IDM_SELECT_ALL, "Select &All"), this, [this]() { GetPanel()->SelectAll(true); });
  a->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_A));
  edit->addAction(M(IDM_DESELECT_ALL, "Deselect All"), this, [this]() { GetPanel()->SelectAll(false); });
  edit->addAction(M(IDM_INVERT_SELECTION, "&Invert Selection"), this, [this]() { GetPanel()->InvertSelection(); });
  edit->addAction(M(IDM_SELECT, "Select..."), this, [this]() { GetPanel()->SelectByMask(true); });
  edit->addAction(M(IDM_DESELECT, "Deselect..."), this, [this]() { GetPanel()->SelectByMask(false); });
  edit->addSeparator();
  edit->addAction(M(IDM_SELECT_BY_TYPE, "Select by Type"), this, [this]() { GetPanel()->SelectByType(true); });
  edit->addAction(M(IDM_DESELECT_BY_TYPE, "Deselect by Type"), this, [this]() { GetPanel()->SelectByType(false); });

  // ---- View ----
  QMenu *view = menuBar()->addMenu(M(IDM_VIEW, "&View"));
  auto *group = new QActionGroup(view);
  const UInt32 ids[4] = { IDM_VIEW_LARGE_ICONS, IDM_VIEW_SMALL_ICONS, IDM_VIEW_LIST, IDM_VIEW_DETAILS };
  const char *fall[4] = { "Lar&ge Icons", "S&mall Icons", "&List", "&Details" };
  for (int i = 0; i < 4; i++)
  {
    _viewActions[i] = view->addAction(M(ids[i], fall[i]), this, [this, i]() { GetPanel()->SetViewMode(i); });
    _viewActions[i]->setCheckable(true);
    _viewActions[i]->setShortcut(QKeySequence(Qt::CTRL | (Qt::Key_1 + i)));
    group->addAction(_viewActions[i]);
  }
  view->addSeparator();
  {
    // upstream's MyLoadMenu names these as the columns
    static const struct { UInt32 Id; PROPID PropID; const char *Fallback; } kSorts[] =
    {
      { IDS_PROP_NAME, kpidName, "Name" },
      { IDS_PROP_FILE_TYPE, kpidExtension, "Type" },
      { IDS_PROP_MTIME, kpidMTime, "Modified" },
      { IDS_PROP_SIZE, kpidSize, "Size" },
      { IDM_VIEW_ARANGE_NO_SORT, kpidNoProperty, "Unsorted" }
    };
    auto *sorts = new QActionGroup(view);
    // none is checked when another column sorts
    sorts->setExclusionPolicy(QActionGroup::ExclusionPolicy::ExclusiveOptional);
    for (int i = 0; i < 5; i++)
    {
      const PROPID propID = kSorts[i].PropID;
      a = view->addAction(M(kSorts[i].Id, kSorts[i].Fallback), this, [this, propID]() { GetPanel()->SortBy(propID); });
      a->setCheckable(true);
      a->setShortcut(QKeySequence(Qt::CTRL | (Qt::Key_F3 + i)));
      a->setActionGroup(sorts);
      connect(view, &QMenu::aboutToShow, a, [this, a, propID]() {
        a->setChecked(GetPanel()->SortPropID() == propID);
      });
    }
  }
  view->addSeparator();
  _flatAction = view->addAction(M(IDM_VIEW_FLAT_VIEW, "&Flat View"), this, [this](bool on) { GetPanel()->SetFlatMode(on); });
  _flatAction->setCheckable(true);
  _twoPanelsAction = view->addAction(M(IDM_VIEW_TWO_PANELS, "&2 Panels"), this, [this]() { SwitchOnOffOnePanel(); });
  _twoPanelsAction->setCheckable(true);
  _twoPanelsAction->setShortcut(QKeySequence(Qt::Key_F9));
  {
    // as upstream: named by today's date, and the choices by the time now
    QMenu *times = view->addMenu(QString());
    const auto fill = [this, times]() {
      static const int kLevels[] = { kTimestampPrintLevel_DAY, kTimestampPrintLevel_MIN, kTimestampPrintLevel_SEC,
          kTimestampPrintLevel_NTFS, kTimestampPrintLevel_NS };
      FILETIME ft;
      unsigned ns100 = 0;
      timespec now;
      clock_gettime(CLOCK_REALTIME, &now);
      FiTime_To_FILETIME_ns100(now, ft, ns100);
      const auto text = [&ft, ns100](int level) {
        char s[64];
        return QString::fromLatin1(ConvertUtcFileTimeToString2(ft, ns100, s, level) ? s : "");
      };
      times->setTitle(text(kTimestampPrintLevel_DAY));
      times->clear();
      auto *levels = new QActionGroup(times->menuAction());
      for (const int level : kLevels)
      {
        QAction *t = times->addAction(text(level), this, [this, level]() {
          for (Panel *p : _panels)
            p->SetTimestampLevel(level);
        });
        t->setCheckable(true);
        t->setActionGroup(levels);
        t->setChecked(GetPanel()->TimestampLevel() == level);
      }
      QAction *utc = times->addAction(QStringLiteral("UTC"), this, [this](bool on) {
        g_Timestamp_Show_UTC = on;
        for (Panel *p : _panels)
          p->SetTimestampLevel(p->TimestampLevel());
      });
      utc->setCheckable(true);
      utc->setChecked(g_Timestamp_Show_UTC);
    };
    fill();
    connect(view, &QMenu::aboutToShow, times, fill);
  }
  {
    QMenu *toolbars = view->addMenu(M(IDM_VIEW_TOOLBARS, "Toolbars"));
    FillToolbarsMenu(toolbars);
    connect(view, &QMenu::aboutToShow, toolbars, [this, toolbars]() {
      toolbars->clear();
      FillToolbarsMenu(toolbars);
    });
  }
  view->addSeparator();
  a = view->addAction(M(IDM_OPEN_ROOT_FOLDER, "Open Root Folder"), this, [this]() { GetPanel()->OpenRootFolder(); });
  a->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backslash));
  a = view->addAction(M(IDM_OPEN_PARENT_FOLDER, "Up One Level"), this, [this]() { GetPanel()->OpenParentFolder(); });
  a->setShortcutContext(Qt::WidgetShortcut); // Backspace handled by the panel
  a = view->addAction(M(IDM_FOLDERS_HISTORY, "Folders History..."), this, &MainWindow::FoldersHistory);
  a->setShortcut(Qt::ALT | Qt::Key_F12);
  view->addSeparator();
  a = view->addAction(M(IDM_VIEW_REFRESH, "R&efresh"), this, [this]() { GetPanel()->RefreshListCtrl_SaveFocused(); });
  a->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_R));
  a = view->addAction(M(IDM_VIEW_AUTO_REFRESH, "Auto Refresh"), this, [this](bool on) {
    for (Panel *p : _panels)
      p->SetAutoRefresh(on);
  });
  a->setCheckable(true);
  a->setChecked(GetPanel()->AutoRefresh());
  a = view->addAction(UiString(IDS_Z7QT_GO_TO_PATH), this, [this]() { GetPanel()->FocusAddressBar(); });
  a->setShortcuts({ QKeySequence(Qt::CTRL | Qt::Key_L), QKeySequence(Qt::ALT | Qt::Key_D) });

  // ---- Favorites (upstream IDM_FAVORITES, AppState FastFolders) ----
  _favoritesMenu = menuBar()->addMenu(M(IDM_FAVORITES, "F&avorites"));
  RebuildFavoritesMenu();

  // ---- Tools ----
  QMenu *tools = menuBar()->addMenu(M(IDM_TOOLS, "&Tools"));
  tools->addAction(M(kLang_AddToArchive, "Add to archive..."), this, [this]() { GetPanel()->AddToArchive(); });
  tools->addAction(M(kLang_ExtractFiles, "Extract files..."), this, [this]() { GetPanel()->ExtractArchives(); });
  tools->addAction(M(kLang_TestArchive, "Test archive"), this, [this]() { GetPanel()->TestArchives(); });
  tools->addSeparator();
  tools->addAction(M(IDM_OPTIONS, "&Options..."), this, &MainWindow::Options);
  tools->addSeparator();
  tools->addAction(M(IDM_BENCHMARK, "&Benchmark"), this, []() { RunBenchmark(false); });
  tools->addAction(MSuffixed(IDM_BENCHMARK, " 2"), this, []() { RunBenchmark(true); });
  tools->addSeparator();
  tools->addAction(M(IDM_TEMP_DIR, "Delete Temporary Files..."), this, &MainWindow::DeleteTempFiles);

  // ---- Help ----
  QMenu *help = menuBar()->addMenu(M(IDM_HELP, "&Help"));
  // (upstream's "FM/index.htm": the site's names are in lower case)
  a = help->addAction(M(IDM_HELP_CONTENTS, "&Contents..."), this, []() { ShowHelpWindow("fm/index.htm"); });
  a->setShortcut(Qt::Key_F1);
  help->addAction(M(IDM_ABOUT, "&About 7-Zip..."), this, &MainWindow::About);
}

// upstream's ToolbarsMask (App.h)
enum { kToolbar_Text = 1, kToolbar_Large = 2, kToolbar_Standard = 4, kToolbar_Archive = 8 };

// the View menu's Toolbars, also as the toolbar's own menu
void MainWindow::FillToolbarsMenu(QMenu *menu)
{
  static const struct { UInt32 Id; UInt32 Flag; const char *Fallback; } kItems[] =
  {
    { IDM_VIEW_ARCHIVE_TOOLBAR, kToolbar_Archive, "Archive Toolbar" },
    { IDM_VIEW_STANDARD_TOOLBAR, kToolbar_Standard, "Standard Toolbar" },
    { IDM_VIEW_TOOLBARS_LARGE_BUTTONS, kToolbar_Large, "Large Buttons" },
    { IDM_VIEW_TOOLBARS_SHOW_BUTTONS_TEXT, kToolbar_Text, "Show Buttons Text" }
  };
  for (const auto &k : kItems)
  {
    if (k.Flag == kToolbar_Large)
      menu->addSeparator();
    QAction *a = menu->addAction(M(k.Id, k.Fallback), this, [this, flag = k.Flag](bool on) {
      const UInt32 mask = ReadToolbarsMask() & 0xF;
      SaveToolbarsMask(on ? mask | flag : mask & ~flag);
      // not from inside the toolbar's own menu
      QTimer::singleShot(0, this, &MainWindow::FillToolBar);
    });
    a->setCheckable(true);
    a->setChecked((ReadToolbarsMask() & k.Flag) != 0);
  }
}

// a right click on the toolbar or the menu bar: not Qt's menu, which hides
// the toolbar without the View menu and the settings knowing it
QMenu *MainWindow::createPopupMenu()
{
  auto *menu = new QMenu(this);
  FillToolbarsMenu(menu);
  return menu;
}

void MainWindow::CreateToolBar()
{
  _toolBar = addToolBar(MSuffixed(IDM_VIEW_TOOLBARS, ""));
  _toolBar->setObjectName(QStringLiteral("StandardToolbar"));
  _toolBar->setMovable(false);
  FillToolBar();
}

// One toolbar with the buttons of both of upstream's: Add, Extract and Test
// are the archive one's
void MainWindow::FillToolBar()
{
  const UInt32 mask = ReadToolbarsMask();
  const bool standard = mask & kToolbar_Standard, archive = mask & kToolbar_Archive;
  QToolBar *tb = _toolBar;
  qDeleteAll(tb->actions());
  tb->clear();
  tb->setToolButtonStyle((mask & kToolbar_Text) ? Qt::ToolButtonTextUnderIcon : Qt::ToolButtonIconOnly);
  const int size = tb->style()->pixelMetric(QStyle::PM_ToolBarIconSize, nullptr, tb);
  const int large = qMax(48, size);
  tb->setIconSize((mask & kToolbar_Large) ? QSize(large, large) : QSize(size, size));
  if (standard)
  {
    tb->addAction(ThemeIcon("go-up"), M(IDM_OPEN_PARENT_FOLDER, "Up"), this, [this]() { GetPanel()->OpenParentFolder(); });
    tb->addAction(ThemeIcon("computer"), M(IDM_OPEN_ROOT_FOLDER, "Root"), this, [this]() { GetPanel()->OpenRootFolder(); });
    tb->addSeparator();
  }
  if (archive)
  {
    tb->addAction(ThemeIcon("archive-insert"), M(IDS_ADD, "Add"), this, [this]() { GetPanel()->AddToArchive(); });
    tb->addAction(ThemeIcon("archive-extract"), M(IDS_EXTRACT, "Extract"), this, [this]() { GetPanel()->ExtractArchives(); });
    tb->addAction(ThemeIcon("dialog-ok-apply"), M(IDS_TEST, "Test"), this, [this]() { GetPanel()->TestArchives(); });
  }
  if (standard)
  {
    tb->addAction(ThemeIcon("edit-copy"), M(IDS_BUTTON_COPY, "Copy"), this, [this]() { OnCopy(false, false); });
    tb->addAction(ThemeIcon("go-jump"), M(IDS_BUTTON_MOVE, "Move"), this, [this]() { OnCopy(true, false); });
    tb->addAction(ThemeIcon("edit-delete"), M(IDS_BUTTON_DELETE, "Delete"), this, [this]() { GetPanel()->DeleteItems(true); });
    tb->addSeparator();
    tb->addAction(ThemeIcon("document-properties"), M(IDS_BUTTON_INFO, "Info"), this, [this]() { GetPanel()->Properties(); });
  }
  tb->setVisible(standard || archive);
}

// upstream OptionsDialog(): after OK or Apply, a new language reloads the
// menus and toolbars (MyLoadMenu, ReloadToolbars, ReloadLangItems), then
// every panel is refreshed (SetListSettings, RefreshAllPanels)
void MainWindow::Options()
{
  bool langWasChanged = false;
  if (!OptionsDialog(langWasChanged))
    return;
  if (langWasChanged)
    Retranslate();
  for (Panel *p : _panels)
    p->ApplySettings();
}

void MainWindow::FoldersHistory()
{
  QStringList folders = GetPanel()->History();
  const qsizetype num = folders.size();
  QString path;
  const bool open = ShowHistoryDialog(this, folders, path);
  if (folders.size() != num)
    for (Panel *p : _panels)
      p->SetHistory(folders);
  if (!open)
    return;
  GetPanel()->BindToPathAndRefresh(ToU(path));
  GetPanel()->FocusList();
}

void MainWindow::DeleteTempFiles()
{
  Panel *panel = GetPanel();
  const UString path = ShowTempFilesDialog(this, [panel](const UString &p) { panel->OpenOutside(p); });
  if (!path.IsEmpty())
  {
    panel->BindToPathAndRefresh(path);
    panel->FocusList();
  }
}

void MainWindow::Retranslate()
{
  LoadQtTranslations();
  // the old menus may be running the action that opened Options, so they
  // go once control is back in the event loop
  QMenuBar *bar = menuBar();
  const QList<QMenu *> menus = bar->findChildren<QMenu *>(Qt::FindDirectChildrenOnly);
  bar->clear();
  for (QMenu *m : menus)
    m->deleteLater();
  if (_toolBar)
  {
    removeToolBar(_toolBar);
    _toolBar->deleteLater();
  }
  CreateMenus();
  CreateToolBar();
  SyncViewChecks();
  for (Panel *p : _panels)
    p->Retranslate();
}

void MainWindow::SetFavorite(int index)
{
  UStringVector f;
  ReadFastFolders(f);
  while (f.Size() <= (unsigned)index)
    f.Add(UString());
  f[(unsigned)index] = GetPanel()->CurrentFolderPrefix();
  SaveFastFolders(f);
  RebuildFavoritesMenu();
}

void MainWindow::OpenFavorite(const QString &path)
{
  if (path.isEmpty())
    return;
  GetPanel()->BindToPathAndRefresh(ToU(path));
  GetPanel()->FocusList();
}

void MainWindow::RebuildFavoritesMenu()
{
  _favoritesMenu->clear();
  UStringVector fast;
  ReadFastFolders(fast);
  QMenu *add = _favoritesMenu->addMenu(M(IDM_ADD_TO_FAVORITES, "&Add folder to Favorites as"));
  _favoritesMenu->addSeparator();
  for (int i = 0; i < 10; i++)
  {
    const QString path = (unsigned)i < fast.Size() ? ToQ(fast[(unsigned)i]) : QString();
    QAction *set = add->addAction(M(IDS_BOOKMARK, "Bookmark") + QStringLiteral(" %1").arg(i), this, [this, i]() { SetFavorite(i); });
    set->setShortcut(QKeySequence(Qt::ALT | Qt::SHIFT | (Qt::Key_0 + i)));
    QAction *go = _favoritesMenu->addAction(QStringLiteral("%1  %2").arg(i).arg(path.isEmpty() ? QStringLiteral("-") : path),
        this, [this, path]() { OpenFavorite(path); });
    go->setShortcut(QKeySequence(Qt::ALT | (Qt::Key_0 + i)));
    go->setEnabled(!path.isEmpty());
  }
}

void MainWindow::About()
{
  QMessageBox::about(this, M(kLang_AboutTitle, "About 7-Zip"),
      QStringLiteral("<b>7zfm-qt</b> %1<br><br>%3<br>"
      "7-Zip engine %2, Copyright (c) 1999-2026 Igor Pavlov.<br>"
      "GNU LGPL (with unRAR license restriction).")
      .arg(QStringLiteral(Z7QT_VERSION), QStringLiteral(MY_VERSION_NUMBERS),
          UiString(IDS_Z7QT_ABOUT).toHtmlEscaped()));
}
