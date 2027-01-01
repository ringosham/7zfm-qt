// TempFilesDialog.cpp -- see TempFilesDialog.h

#include "TempFilesDialog.h"

#include "ItemSort.h"
#include "ListFormat.h"
#include "UiLang.h"

#include "Common/IntToString.h"
#include "Windows/ErrorMsg.h"
#include "Windows/FileFind.h"
#include "Windows/FileName.h"
#include "Windows/PropVariantConv.h"
#include "7zip/UI/Common/PropIDUtils.h"
#include "7zip/UI/FileManager/FormatUtils.h"
#include "7zip/UI/FileManager/PropertyNameRes.h"
#include "7zip/UI/FileManager/RegistryUtils.h"
#include "7zip/UI/FileManager/resource.h"

#include "IconProvider.h"

#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QStyle>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

using namespace NWindows;
using namespace NFile;

namespace fs = std::filesystem;

void AddSizeValue(UString &s, UInt64 value);

namespace {

struct CItem
{
  NFind::CFileInfo Info;
  // a folder's contents; counting stops at a limit
  UInt64 Size = 0;
  UInt32 NumFiles = 0, NumDirs = 0, NumRootItems = 0;
  bool WasInterrupted = false;
  NFind::CFileInfo Sub;  // the one thing in it, if it is one

  bool IsLink() const { return Info.IsPosixLink(); }
  UString Name() const { return fs2us(Info.Name); }
  const wchar_t *Plus() const { return WasInterrupted ? L"+" : L""; }
};

// a menu's text without its shortcut
QString MenuText(UInt32 id)
{
  return UiString(id).section(QLatin1Char('\t'), 0, 0);
}

int CompareNames(const UString &a, const UString &b)
{
  return CompareFileNames_ForFolderList(a, b);
}

// upstream CBrowseEnumerator
void Count(CItem &item, const FString &path, unsigned level)
{
  const auto isEnough = [&item]() { return item.NumFiles >= 2000 || item.NumDirs >= 200; };
  FString prefix = path;
  prefix.Add_PathSepar();
  CObjectVector<FString> dirs;
  {
    NFind::CEnumerator enumerator;
    enumerator.SetDirPrefix(prefix);
    NFind::CDirEntry e;
    bool found;
    while (enumerator.Next(e, found) && found)
    {
      NFind::CFileInfo fi;
      if (!enumerator.Fill_FileInfo(e, fi, false))  // followLink
        continue;
      if (level == 0 && item.NumRootItems++ == 0)
        item.Sub = fi;
      if (fi.IsDir())
      {
        item.NumDirs++;
        dirs.Add(fi.Name);
      }
      else
      {
        item.NumFiles++;
        item.Size += fi.Size;
      }
      if ((level != 0 || item.NumRootItems > 1) && isEnough())
      {
        item.WasInterrupted = true;
        return;
      }
    }
  }
  FOR_VECTOR (i, dirs)
  {
    if (isEnough())
      item.WasInterrupted = true;
    if (item.WasInterrupted)
      return;
    Count(item, prefix + dirs[i], level + 1);
  }
}

// 7zO.XXXXXX here (Panel::CreateTempDir), 7zO and 8 digits by 7-Zip: O for
// opened, E for dragged or copied, S for an installer's
bool IsTempName(const FString &name)
{
  if (!name.IsPrefixedBy("7zO") && !name.IsPrefixedBy("7zE") && !name.IsPrefixedBy("7zS"))
    return false;
  const char *s = name.Ptr(3);
  if (*s == '.')
    s++;
  const size_t n = strlen(s);
  return (n == 6 || n == 8) && std::all_of(s, s + n, [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); });
}

// Windows doesn't delete a file that a program has open. Here that would work,
// and a nested archive that is open in a panel couldn't be written back.
bool IsInUse(const fs::path &path)
{
  // as /proc has it: ~/.cache may be a link
  std::error_code ec;
  const fs::path dir = fs::canonical(path.parent_path(), ec);
  const std::string file = (ec ? path : dir / path.filename()).string(), prefix = file + '/';
  ec.clear();
  for (fs::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec))
  {
    const std::string pid = it->path().filename().string();
    if (pid.find_first_not_of("0123456789") != std::string::npos)
      continue;
    std::error_code ec2, ec3;
    for (fs::directory_iterator fd(it->path() / "fd", ec2); !ec2 && fd != fs::directory_iterator(); fd.increment(ec2))
    {
      const std::string target = fs::read_symlink(fd->path(), ec3).string();
      if (!ec3 && (target == file || target.compare(0, prefix.size(), prefix) == 0))
        return true;
    }
  }
  return false;
}

// folders that were extracted without the right to delete in them
void MakeWritable(const fs::path &dir)
{
  struct stat st;
  if (lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
    return;
  chmod(dir.c_str(), (st.st_mode & 07777) | S_IRWXU);
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    MakeWritable(it->path());
}

// 0 or errno
int Delete(const FString &pathF)
{
  const fs::path path(pathF.Ptr());
  if (IsInUse(path))
    return EBUSY;
  std::error_code ec;
  fs::remove_all(path, ec);  // (not through links)
  if (ec)
  {
    MakeWritable(path);
    ec.clear();
    fs::remove_all(path, ec);
  }
  return ec.value();
}

UString TimeText(const NFind::CFileInfo &fi, int level)
{
  char s[64];
  FILETIME ft;
  FiTime_To_FILETIME(fi.MTime, ft);
  s[0] = 0;
  if (!FILETIME_IsZero(ft))
    ConvertUtcFileTimeToString(ft, s, level);
  return UString(s);
}

void AddProp(UString &s, UInt32 id, const UString &value)
{
  s += "\n    ";
  s += LangString(id);
  s += ": ";
  s += value;
}

void AddFileProps(UString &s, const NFind::CFileInfo &fi, const UString &size)
{
  s += fs2us(fi.Name);
  if (fi.IsDir())
    s.Add_PathSepar();
  char attrib[64];
  ConvertWinAttribToString(attrib, fi.GetWinAttrib());
  AddProp(s, IDS_PROP_ATTRIBUTES, UString(attrib));
  s += size;
  AddProp(s, IDS_PROP_MTIME, TimeText(fi, kTimestampPrintLevel_SEC));
}

class CTempFilesDialog : public QDialog
{
public:
  UString OpenInPanel;

  CTempFilesDialog(QWidget *parent, const std::function<void(const UString &)> &openOutside);

protected:
  bool eventFilter(QObject *obj, QEvent *e) override;

private:
  void Load(const UString &dir, const std::set<QString> &selected = {}, const QString &focused = {});
  void Reload();
  void SortBy(int column);
  void GoUp();
  void Enter(bool outside);
  void OnDelete();
  void OnMenu(const QPoint &pos);
  void ShowProps(const CItem &item);
  UString PropsText(const CItem &item) const;
  std::vector<const CItem *> Selected() const;
  void Error(int error, const UString &path);
  // a link could lead to files that aren't temporary
  bool IsBlockedLink(const CItem &item);

  const std::function<void(const UString &)> &_openOutside;
  UString _tempDir, _dir;  // with '/'
  std::vector<CItem> _items;
  int _sortColumn = 1;  // as upstream: the oldest first
  bool _ascending = true;
  bool _showDots = false;
  QTreeWidget *_list;
  QLineEdit *_path;
  QToolButton *_up;
};

enum { kName, kTime, kSize, kFiles, kDirs, kSubName, kNumColumns };

CTempFilesDialog::CTempFilesDialog(QWidget *parent, const std::function<void(const UString &)> &openOutside):
    QDialog(parent), _openOutside(openOutside)
{
  setWindowTitle(UiStringPlain(IDM_TEMP_DIR).remove(QLatin1String("...")));
  CFmSettings st;
  st.Load();
  _showDots = st.ShowDots;

  auto *remove = new QPushButton(UiString(IDS_BUTTON_DELETE));
  auto *refresh = new QPushButton(MenuText(IDM_VIEW_REFRESH));
  _up = new QToolButton;
  _up->setIcon(QIcon::fromTheme(QStringLiteral("go-up"), style()->standardIcon(QStyle::SP_FileDialogToParent)));
  _path = new QLineEdit;
  _path->setReadOnly(true);
  _list = new QTreeWidget;
  _list->setRootIsDecorated(false);
  _list->setUniformRowHeights(true);
  _list->setAllColumnsShowFocus(true);
  _list->setSelectionMode(QAbstractItemView::ExtendedSelection);
  _list->setHeaderLabels({ UiString(IDS_PROP_NAME), UiString(IDS_PROP_MTIME), UiString(IDS_PROP_SIZE),
      UiString(IDS_PROP_FILES), UiString(IDS_PROP_FOLDERS), UiString(IDS_PROP_NAME) + QLatin1String("-2") });
  for (const int c : { kSize, kFiles, kDirs })
    _list->headerItem()->setTextAlignment(c, Qt::AlignRight | Qt::AlignVCenter);
  _list->header()->setSectionsClickable(true);
  _list->header()->setSortIndicatorShown(true);
  _list->installEventFilter(this);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  // Enter opens an item, as upstream
  for (QPushButton *b : { remove, refresh, buttons->button(QDialogButtonBox::Close) })
  {
    b->setAutoDefault(false);
    b->setDefault(false);
  }

  connect(remove, &QPushButton::clicked, this, [this]() { OnDelete(); _list->setFocus(); });
  connect(refresh, &QPushButton::clicked, this, [this]() { Reload(); _list->setFocus(); });
  connect(_up, &QToolButton::clicked, this, [this]() { GoUp(); _list->setFocus(); });
  connect(_list->header(), &QHeaderView::sectionClicked, this, [this](int column) { SortBy(column); });
  connect(_list, &QTreeWidget::itemDoubleClicked, this, [this]() { Enter(false); });
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  auto *top = new QHBoxLayout;
  top->addWidget(remove);
  top->addWidget(refresh);
  top->addStretch();
  auto *path = new QHBoxLayout;
  path->addWidget(_up);
  path->addWidget(_path);
  auto *lay = new QVBoxLayout(this);
  lay->addLayout(top);
  lay->addLayout(path);
  lay->addWidget(_list);
  lay->addWidget(buttons);
  resize(820, 480);

  _tempDir = ToU(QStandardPaths::writableLocation(QStandardPaths::CacheLocation));
  NName::NormalizeDirPathPrefix(_tempDir);
  Load(_tempDir);
  const int widths[kNumColumns] = { 180, 140, 90, 70, 70, 200 };
  for (int c = 0; c < kNumColumns; c++)
    _list->setColumnWidth(c, widths[c]);
  _list->setFocus();
}

void CTempFilesDialog::Error(int error, const UString &path)
{
  QMessageBox::critical(this, QStringLiteral("7-Zip"),
      ToQ(NError::MyFormatMessage(HRESULT_FROM_WIN32((DWORD)error)) + L"\n\n" + path));
}

void CTempFilesDialog::Load(const UString &dir, const std::set<QString> &selected, const QString &focused)
{
  const bool isTop = dir == _tempDir;
  QGuiApplication::setOverrideCursor(Qt::WaitCursor);
  std::vector<CItem> items;
  int error = 0;
  {
    NFind::CEnumerator enumerator;
    enumerator.SetDirPrefix(us2fs(dir));
    NFind::CDirEntry e;
    for (;;)
    {
      bool found;
      if (!enumerator.Next(e, found))
      {
        error = errno;
        break;
      }
      if (!found)
        break;
      CItem item;
      if ((isTop && !IsTempName(e.Name)) || !enumerator.Fill_FileInfo(e, item.Info, false))
        continue;
      item.Size = item.Info.IsDir() ? 0 : item.Info.Size;
      if (item.Info.IsDir())
        Count(item, us2fs(dir) + e.Name, 0);
      items.push_back(item);
    }
  }
  QGuiApplication::restoreOverrideCursor();
  // (the top one is made with the first temporary folder)
  if (error != 0 && !(isTop && error == ENOENT))
  {
    Error(error, dir);
    return;
  }

  std::stable_sort(items.begin(), items.end(), [this](const CItem &a, const CItem &b) {
    if (a.Info.IsDir() != b.Info.IsDir())
      return a.Info.IsDir();
    int res = 0;
    switch (_sortColumn)
    {
      case kTime: res = Compare_FiTime(&a.Info.MTime, &b.Info.MTime); break;
      case kSize: res = MyCompare(a.Size, b.Size); break;
      case kFiles: res = MyCompare(a.NumFiles, b.NumFiles); break;
      case kDirs: res = MyCompare(a.NumDirs, b.NumDirs); break;
      case kSubName: res = CompareNames(a.NumRootItems == 1 ? fs2us(a.Sub.Name) : UString(),
          b.NumRootItems == 1 ? fs2us(b.Sub.Name) : UString()); break;
    }
    if (res == 0)
      res = CompareNames(a.Name(), b.Name());
    return _ascending ? res < 0 : res > 0;
  });

  _items = std::move(items);
  _dir = dir;
  _path->setText(ToQ(dir));
  _up->setEnabled(!isTop);
  _list->header()->setSortIndicator(_sortColumn, _ascending ? Qt::AscendingOrder : Qt::DescendingOrder);
  _list->clear();
  QTreeWidgetItem *current = nullptr;
  if (_showDots && !isTop)
  {
    auto *row = new QTreeWidgetItem(_list, { QStringLiteral("..") });
    row->setIcon(0, GetIconProvider().Folder());
    row->setData(0, Qt::UserRole, -1);
  }
  for (size_t i = 0; i < _items.size(); i++)
  {
    const CItem &item = _items[i];
    const QString name = ToQ(item.Name());
    const auto count = [&item](UInt32 n) { return n == 0 ? QString() : ToQ(NumberToString(n) + item.Plus()); };
    auto *row = new QTreeWidgetItem(_list, { name, ToQ(TimeText(item.Info, kTimestampPrintLevel_MIN)),
        ToQ(ConvertSizeToString(item.Size) + item.Plus()),
        item.IsLink() ? QStringLiteral("Link") : count(item.NumFiles), count(item.NumDirs),
        item.NumRootItems == 1 ? FsToQ(item.Sub.Name) : QString() });
    for (const int c : { kSize, kFiles, kDirs })
      row->setTextAlignment(c, Qt::AlignRight | Qt::AlignVCenter);
    row->setIcon(0, item.Info.IsDir() ? GetIconProvider().Folder() : GetIconProvider().ForFile(name));
    row->setData(0, Qt::UserRole, (int)i);
    if (name == focused)
      current = row;
  }
  if (!current)
    current = _list->topLevelItem(0);
  // the first one is selected only when a folder is opened: after a delete
  // another Del must not take the next
  if (current)
    _list->setCurrentItem(current, 0, selected.empty() && focused.isEmpty() ?
        QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows : QItemSelectionModel::SelectionFlags(QItemSelectionModel::NoUpdate));
  for (int i = 0; i < _list->topLevelItemCount(); i++)
    if (selected.count(_list->topLevelItem(i)->text(0)) != 0)
      _list->topLevelItem(i)->setSelected(true);
}

std::vector<const CItem *> CTempFilesDialog::Selected() const
{
  std::vector<const CItem *> res;
  for (int i = 0; i < _list->topLevelItemCount(); i++)
  {
    const QTreeWidgetItem *row = _list->topLevelItem(i);
    const int index = row->data(0, Qt::UserRole).toInt();
    if (row->isSelected() && index >= 0)
      res.push_back(&_items[(size_t)index]);
  }
  return res;
}

void CTempFilesDialog::Reload()
{
  std::set<QString> names;
  for (const CItem *item : Selected())
    names.insert(ToQ(item->Name()));
  // (a '/' is no item's name: nothing is to be selected)
  Load(UString(_dir), names, _list->currentItem() ? _list->currentItem()->text(0) : QStringLiteral("/"));
}

void CTempFilesDialog::SortBy(int column)
{
  _ascending = column == _sortColumn ? !_ascending : column == kName || column == kSubName;
  _sortColumn = column;
  Reload();
}

void CTempFilesDialog::GoUp()
{
  if (_dir == _tempDir)
    return;
  UString dir = _dir;
  dir.DeleteBack();
  const unsigned pos = (unsigned)(dir.ReverseFind_PathSepar() + 1);
  const QString name = ToQ(dir.Ptr(pos));
  dir.DeleteFrom(pos);
  Load(dir, { name }, name);
}

bool CTempFilesDialog::IsBlockedLink(const CItem &item)
{
  if (!item.IsLink())
    return false;
  QMessageBox::critical(this, QStringLiteral("7-Zip"), QStringLiteral("link opening was blocked by 7-Zip"));
  return true;
}

void CTempFilesDialog::Enter(bool outside)
{
  const QList<QTreeWidgetItem *> rows = _list->selectedItems();
  if (rows.size() != 1)
    return;
  const int index = rows[0]->data(0, Qt::UserRole).toInt();
  if (index < 0)
  {
    GoUp();
    return;
  }
  const CItem item = _items[(size_t)index];
  if (IsBlockedLink(item))
    return;
  if (item.Info.IsDir() && !outside)
    Load(_dir + item.Name() + L"/");
  else
    _openOutside(_dir + item.Name());
}

UString CTempFilesDialog::PropsText(const CItem &item) const
{
  UString s, size, value;
  if (item.NumDirs != 0)
    AddProp(size, IDS_PROP_FOLDERS, NumberToString(item.NumDirs) + item.Plus());
  if (item.NumFiles != 0)
    AddProp(size, IDS_PROP_FILES, NumberToString(item.NumFiles) + item.Plus());
  AddSizeValue(value, item.Size);
  AddProp(size, IDS_PROP_SIZE, value + item.Plus());
  AddFileProps(s, item.Info, size);
  if (item.NumRootItems == 1)
  {
    s += "\n----------------\n";
    size.Empty();
    if (!item.Sub.IsDir())
    {
      value.Empty();
      AddSizeValue(value, item.Sub.Size);
      AddProp(size, IDS_PROP_SIZE, value);
    }
    AddFileProps(s, item.Sub, size);
  }
  return s;
}

void CTempFilesDialog::ShowProps(const CItem &item)
{
  QMessageBox box(QMessageBox::NoIcon, UiStringPlain(IDS_PROPERTIES), ToQ(PropsText(item)), QMessageBox::Ok, this);
  box.setTextFormat(Qt::PlainText);
  box.exec();
}

void CTempFilesDialog::OnDelete()
{
  const std::vector<const CItem *> items = Selected();
  if (items.empty())
    return;
  UInt32 titleID = IDS_CONFIRM_ITEMS_DELETE, messageID = IDS_WANT_TO_DELETE_ITEMS;
  UString param, details;
  if (items.size() == 1)
  {
    const bool isDir = items[0]->Info.IsDir();
    titleID = isDir ? IDS_CONFIRM_FOLDER_DELETE : IDS_CONFIRM_FILE_DELETE;
    messageID = isDir ? IDS_WANT_TO_DELETE_FOLDER : IDS_WANT_TO_DELETE_FILE;
    param = items[0]->Name();
    details = PropsText(*items[0]);
  }
  else
  {
    param = NumberToString((UInt32)items.size());
    for (size_t i = 0; i < items.size(); i++)
    {
      if (i == 10)
      {
        details += "...";
        break;
      }
      details += items[i]->Name();
      details += items[i]->Info.IsDir() ? L"/\n" : L"\n";
    }
  }
  QMessageBox box(QMessageBox::Question, UiString(titleID),
      ToQ(MyFormatNew(messageID, param) + L"\n\n" + details),
      QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, this);
  box.setTextFormat(Qt::PlainText);
  if (box.exec() != QMessageBox::Yes)
    return;
  QGuiApplication::setOverrideCursor(Qt::WaitCursor);
  int error = 0;
  UString path;
  for (const CItem *item : items)
  {
    path = _dir + item->Name();
    error = Delete(us2fs(path));
    if (error != 0)
      break;
  }
  QGuiApplication::restoreOverrideCursor();
  if (error != 0)
    Error(error, path);
  Reload();
}

void CTempFilesDialog::OnMenu(const QPoint &pos)
{
  const std::vector<const CItem *> items = Selected();
  QMenu menu(this);
  const auto text = [](UInt32 id, const char *key) { return MenuText(id) + QLatin1Char('\t') + QLatin1String(key); };
  QAction *remove = nullptr, *outside = nullptr, *open = nullptr, *props = nullptr;
  if (!items.empty())
    remove = menu.addAction(text(IDS_BUTTON_DELETE, "Delete"));
  if (items.size() <= 1)
  {
    menu.addSeparator();
    outside = menu.addAction(text(IDM_OPEN_OUTSIDE, "Shift+Enter"));
    open = menu.addAction(MenuText(IDM_OPEN_OUTSIDE) + QLatin1String(" : 7-Zip"));
  }
  if (items.size() == 1)
  {
    menu.addSeparator();
    props = menu.addAction(text(IDS_PROPERTIES, "Alt+Enter"));
  }
  const QAction *a = menu.exec(pos);
  if (!a)
    return;
  if (a == remove)
    OnDelete();
  else if (a == props)
    ShowProps(*items[0]);
  else
  {
    // the folder itself if no item is selected
    if (!items.empty() && IsBlockedLink(*items[0]))
      return;
    const UString path = items.empty() ? _dir : _dir + items[0]->Name();
    if (a == outside)
      _openOutside(path);
    else if (a == open)
    {
      OpenInPanel = path;
      accept();
    }
  }
}

bool CTempFilesDialog::eventFilter(QObject *obj, QEvent *e)
{
  if (obj != _list)
    return QDialog::eventFilter(obj, e);
  if (e->type() == QEvent::ContextMenu)
  {
    const auto *c = static_cast<QContextMenuEvent *>(e);
    OnMenu(c->reason() == QContextMenuEvent::Keyboard && _list->currentItem() ?
        _list->viewport()->mapToGlobal(_list->visualItemRect(_list->currentItem()).center()) : c->globalPos());
    return true;
  }
  if (e->type() != QEvent::KeyPress)
    return QDialog::eventFilter(obj, e);
  const auto *k = static_cast<QKeyEvent *>(e);
  const bool ctrl = k->modifiers() & Qt::ControlModifier;
  switch (k->key())
  {
    case Qt::Key_Return:
    case Qt::Key_Enter:
      if (k->modifiers() & Qt::AltModifier)
      {
        const std::vector<const CItem *> items = Selected();
        if (items.size() == 1)
          ShowProps(*items[0]);
      }
      else
        Enter((k->modifiers() & Qt::ShiftModifier) != 0);
      return true;
    case Qt::Key_Backspace: GoUp(); return true;
    case Qt::Key_Delete: OnDelete(); return true;
    case Qt::Key_R: if (ctrl) { Reload(); return true; } break;
    case Qt::Key_F3: if (ctrl) { SortBy(kName); return true; } break;
    case Qt::Key_F5: if (ctrl) { SortBy(kTime); return true; } break;
    case Qt::Key_F6: if (ctrl) { SortBy(kSize); return true; } break;
  }
  return QDialog::eventFilter(obj, e);
}

}

UString ShowTempFilesDialog(QWidget *parent, const std::function<void(const UString &path)> &openOutside)
{
  CTempFilesDialog d(parent, openOutside);
  d.exec();
  return d.OpenInPanel;
}
