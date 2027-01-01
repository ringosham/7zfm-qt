// PanelDrop.cpp -- files dropped on a panel or the window (upstream
// PanelDrag.cpp: CDropTarget, CompressDropFiles).
//
// As upstream, files from other programs become a new archive, files from the
// other panel are copied, and a drag with the right button asks. Few programs
// here drag with that button, so unlike upstream Ctrl and Shift also copy and
// move files from other programs.

#include "Panel.h"
#include "UiLang.h"

#include "Common/StringConvert.h"

#include "Windows/PropVariant.h"

#include "7zip/PropID.h"
#include "7zip/UI/Common/ArchiveName.h"
#include "7zip/UI/Explorer/resource.h"
#include "7zip/UI/FileManager/LangUtils.h"
#include "7zip/UI/FileManager/resource.h"

#include "FolderModel.h"
#include "QtConv.h"
#include "ShellCommand.h"

#include <QAbstractItemView>
#include <QDir>
#include <QDropEvent>
#include <QFileInfo>
#include <QMenu>
#include <QMimeData>
#include <QPointer>
#include <QRubberBand>
#include <QTimer>
#include <QTreeView>
#include <QUrl>

using namespace NWindows;

#define IDS_CANCEL_LANG 402

QPointer<Panel> Panel::s_dragSource;
bool Panel::s_dragIsRight = false;

static QStringList LocalFiles(const QDropEvent *e)
{
  QStringList paths;
  for (const QUrl &u : e->mimeData()->urls())
    if (u.isLocalFile())
    {
      QString path = u.toLocalFile();
      while (path.size() > 1 && path.endsWith(QLatin1Char('/')))  // some send a folder so
        path.chop(1);
      paths << path;
    }
  return paths;
}

bool Panel::HasDroppableFiles(const QDropEvent *e)
{
  if (s_dragSource && s_dragSource->DragsArchiveItems())
    return true;
  const QList<QUrl> urls = e->mimeData()->urls();
  return !urls.isEmpty() && urls.first().isLocalFile();
}

// The folder on disk that a drop there goes to, with (row) at that folder's
// item, or -1 for the panel's own folder; empty in an archive.
UString Panel::DropFolder(QAbstractItemView *view, const QPoint &pos, int &row) const
{
  row = -1;
  if (!_parentFolders.isEmpty())
    return UString();
  const bool isDrives = IsFSDrivesFolder();
  if (!IsFSFolder() && !isDrives)
    return UString();
  if (view)
  {
    const QModelIndex i = view->indexAt(pos);
    if (i.isValid() && !_model->IsParentRow(i.row()) && _model->IsFolder(i.row()))
    {
      UString path;
      if (isDrives)
      {
        NCOM::CPropVariant prop;
        if (_folder->GetProperty(_model->RealIndex(i.row()), kpidPath, &prop) == S_OK && prop.vt == VT_BSTR)
          path = prop.bstrVal;
      }
      else
        path = GetFsPath() + _model->ItemRelPath(i.row());
      if (!path.IsEmpty())
      {
        row = i.row();
        if (path.Back() != WCHAR_PATH_SEPARATOR)
          path.Add_PathSepar();
        return path;
      }
    }
  }
  return isDrives ? UString() : GetFsPath();
}

// Not where the files already are, nor into one of them.
static bool CanGoTo(const QStringList &paths, const QString &folder)
{
  for (const QString &p : paths)
  {
    const QString path = QDir::cleanPath(p) + QLatin1Char('/');
    if (folder.startsWith(path) || QFileInfo(QDir::cleanPath(p)).path() + QLatin1Char('/') == folder
        || (folder == QLatin1String("/") && path.count(QLatin1Char('/')) == 2))
      return false;
  }
  return true;
}

// (any place is fine for other programs' files, as they become an archive)
bool Panel::CanDropIn(const UString &folder)
{
  // checked once for each place: there may be many files
  if (_dropChecked != folder)
  {
    _dropChecked = folder;
    _dropCanGo = CanGoTo(_dropPaths, ToQ(folder));
  }
  return _dropCanGo;
}

Panel::CDrop Panel::GetDrop(const QDropEvent *e, QAbstractItemView *view)
{
  CDrop drop;
  if (!HasDroppableFiles(e) || !_folder || FolderAccess_IsBlocked())
    return drop;
  drop.Folder = DropFolder(view, e->position().toPoint(), drop.Row);
  if (!_parentFolders.isEmpty())
  {
    // into the folder that's open; DropFiles() asks first
    if (s_dragSource != this && CanModify())
      drop.Type = (e->modifiers() & Qt::ShiftModifier) ? CDrop::kMove : CDrop::kCopy;
    return drop;
  }
  if (s_dragSource == this && drop.Row < 0)
    return drop;
  if (drop.Folder.IsEmpty())
  {
    // no folder on disk, like the list of drives
    drop.Type = CDrop::kArchive;
    return drop;
  }
  if (!CanDropIn(drop.Folder))
    return drop;
  if (s_dragSource ? s_dragIsRight : _dropIsRight)
    drop.Type = CDrop::kAsk;
  else if (e->modifiers() & Qt::ShiftModifier)
    drop.Type = CDrop::kMove;
  else if (s_dragSource || (e->modifiers() & Qt::ControlModifier))
    drop.Type = CDrop::kCopy;
  else
    drop.Type = CDrop::kArchive;
  // what another program doesn't allow
  if (!s_dragSource && drop.Type == CDrop::kMove && !(e->possibleActions() & Qt::MoveAction))
    drop.Type = CDrop::kCopy;
  return drop;
}

void Panel::ShowDropRow(QAbstractItemView *view, int row)
{
  if (!view || row < 0)
  {
    if (_dropMark)
      _dropMark->hide();
    return;
  }
  if (!_dropMark || _dropMark->parentWidget() != view->viewport())
  {
    delete _dropMark;
    _dropMark = new QRubberBand(QRubberBand::Rectangle, view->viewport());
    _dropMark->setObjectName(QStringLiteral("z7qtDropMark"));
  }
  QRect r = view->visualRect(_model->index(row, 0));
  if (qobject_cast<QTreeView *>(view))
  {
    r.setLeft(0);
    r.setRight(view->viewport()->width() - 1);
  }
  _dropMark->setGeometry(r);
  _dropMark->show();
}

// Accepted wherever it is, as each move then tells whether it can be dropped
// there. Else Qt would send no moves, and ask the window instead.
void Panel::DragEntered(QDropEvent *e)
{
  _dropChecked.Empty();
  _dropPaths = s_dragSource && !s_dragSource->DragsArchiveItems() ? LocalFiles(e) : QStringList();
  e->setAccepted(HasDroppableFiles(e));
}

// Another item may be under the mouse now, and it doesn't move.
void Panel::DragScrolled(QAbstractItemView *view)
{
  if (_dropView != view)
    return;
  int row;
  const UString folder = DropFolder(view, _dropPos, row);
  ShowDropRow(view, CanDropIn(folder) ? row : -1);
}

void Panel::DragOver(QDropEvent *e, QAbstractItemView *view)
{
  // the buttons are up when it's dropped
  _dropIsRight = (e->buttons() & Qt::RightButton) != 0;
  _dropPos = e->position().toPoint();
  _dropView = _parentFolders.isEmpty() ? view : nullptr;
  const CDrop drop = GetDrop(e, view);
  ShowDropRow(view, drop.Type == CDrop::kNone ? -1 : drop.Row);
  if (drop.Type == CDrop::kNone)
  {
    e->ignore();
    return;
  }
  e->setDropAction(drop.Type == CDrop::kMove ? Qt::MoveAction : Qt::CopyAction);
  e->accept();
}

void Panel::DragLeft()
{
  _dropView = nullptr;
  ShowDropRow(nullptr, -1);
  _dropChecked.Empty();
}

void Panel::Drop(QDropEvent *e, QAbstractItemView *view)
{
  const CDrop drop = GetDrop(e, view);
  DragLeft();
  if (drop.Type == CDrop::kNone)
  {
    e->ignore();
    return;
  }
  e->setDropAction(drop.Type == CDrop::kMove ? Qt::MoveAction : Qt::CopyAction);
  e->accept();
  RunDrop(drop, LocalFiles(e), (view ? view->viewport() : this)->mapToGlobal(e->position().toPoint()));
}

void Panel::DropForArchive(QDropEvent *e)
{
  e->setDropAction(Qt::CopyAction);
  e->accept();
  CDrop drop;
  drop.Type = CDrop::kArchive;
  if (_parentFolders.isEmpty() && IsFSFolder())
    drop.Folder = GetFsPath();
  RunDrop(drop, LocalFiles(e), QPoint());
}

// after the drag has ended, as this shows dialogs
void Panel::RunDrop(const CDrop &drop, const QStringList &paths, const QPoint &globalPos)
{
  const QPointer<Panel> self(this), source(s_dragSource);
  QTimer::singleShot(0, this, [self, source, drop, paths, globalPos]() {
    int type = drop.Type;
    if (type == CDrop::kAsk)
    {
      type = self->AskDropType(globalPos);
      if (!self || type == CDrop::kNone)
        return;
    }
    QStringList files = paths;
    UString folder = drop.Folder;
    bool isTemp = false;
    // an archive's items are extracted first
    if (source && source->DragsArchiveItems())
    {
      files = source->ExtractDraggedItems();
      isTemp = true;
      if (type == CDrop::kArchive && folder.IsEmpty())
        folder = ToU(QDir::homePath() + QLatin1Char('/'));  // not in the temp folder
    }
    if (!self || files.isEmpty())
      return;
    if (type == CDrop::kArchive)
    {
      UStringVector names;
      for (const QString &f : files)
        names.Add(ToU(f));
      self->CompressFilesTo(names, folder, !isTemp);
    }
    else
      self->DropFiles(files, type == CDrop::kMove, folder);
  });
}

int Panel::AskDropType(const QPoint &globalPos)
{
  QMenu menu(this);
  const auto add = [&menu](UInt32 id, int type) {
    const QString s = UiString(id);
    // (there is no built-in text for 402)
    menu.addAction(s.isEmpty() && id == IDS_CANCEL_LANG ? QStringLiteral("Cancel") : s)->setData(type);
  };
  add(IDS_COPY, CDrop::kCopy);
  add(IDS_MOVE, CDrop::kMove);
  add(IDS_CONTEXT_COMPRESS, CDrop::kArchive);
  menu.addSeparator();
  add(IDS_CANCEL_LANG, CDrop::kNone);
  const QAction *a = menu.exec(globalPos);
  return a ? a->data().toInt() : (int)CDrop::kNone;
}

// (folder): empty for the one of the first file. (startProcess): not for temp
// files, which don't outlive this process
void Panel::CompressFilesTo(const UStringVector &names, const UString &folder, bool startProcess)
{
  UString prefix = folder;
  if (prefix.IsEmpty())
    prefix = names[0].Left((unsigned)(names[0].ReverseFind_PathSepar() + 1));
  UString baseName;
  const UString arcName = CreateArchiveName(names, false, NULL, baseName);
  UStringVector params;
  params.Add(prefix);
  params.Add(arcName);
  if (startProcess)
    RunOperation(QStringLiteral("--run-add"), params, names);
  else
    RunShellCommand(QStringLiteral("--run-add"), params, names);
  RefreshListCtrl_SaveFocused();
}
