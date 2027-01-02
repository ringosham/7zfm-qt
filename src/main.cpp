// main.cpp -- 7zfm-qt entry point.

#include "Common/Common.h"
#include "Common/StringConvert.h"

#include "Agent.h"
#include "7zip/UI/FileManager/LangUtils.h"
#include "LangIds.h"
#include "7zip/UI/FileManager/ViewSettings.h"

#include "ui/MainWindow.h"
#include "ui/Panel.h"
#include "ui/UiHooksQt.h"
#include "ui/UiLang.h"
#include "ui/DndExtract.h"
#include "ui/DragFolder.h"
#include "ui/FolderModel.h"
#include "ui/Network.h"
#include "ui/ProgressDialog.h"
#include "ui/ShellCommand.h"
#include "ui/TempCleanup.h"
#include "SevenZipG.h"
#include "FmProgress.h"
#include "CompressCall.h"
#include "QtConv.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QThread>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QScrollBar>
#include <QTreeView>
#include <QTreeWidget>
#include <QtTest/QTest>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#ifdef Z7QT_HAVE_XCB
#include <xcb/xcb.h>
#endif
#include <functional>
#include <memory>

// Without a display it can reach, Qt aborts with a core dump, blaming a
// missing xcb-cursor library. Try the displays first, and when none
// answers (over plain SSH, or with a stale DISPLAY), say what's wrong and
// leave instead.
static bool WaylandReachable(const char *name)
{
  std::string path;
  if (name[0] == '/')
    path = name;
  else
  {
    const char *dir = std::getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir)
      return false;
    path = std::string(dir) + '/' + name;
  }
  sockaddr_un addr {};
  if (path.size() >= sizeof(addr.sun_path))
    return false;
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return false;
  const bool ok = ::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0;
  ::close(fd);
  return ok;
}

static bool X11Reachable()
{
#ifdef Z7QT_HAVE_XCB
  xcb_connection_t *c = xcb_connect(nullptr, nullptr);
  const bool ok = !xcb_connection_has_error(c);
  xcb_disconnect(c);
  return ok;
#else
  return true; // Qt will find out
#endif
}

static bool IsSet(const char *var)
{
  const char *v = std::getenv(var);
  return v && *v;
}

static bool CheckDisplay(int argc, char *argv[])
{
  // a platform chosen for Qt (offscreen for the tests, say) is left to Qt
  if (IsSet("QT_QPA_PLATFORM") || IsSet("WAYLAND_SOCKET"))
    return true;
  for (int i = 1; i < argc; i++)
    if (std::strcmp(argv[i], "-platform") == 0 || std::strncmp(argv[i], "-platform=", 10) == 0)
      return true;
  const char *const waylandName = std::getenv("WAYLAND_DISPLAY");
  const bool wayland = waylandName && *waylandName;
  const bool x11 = IsSet("DISPLAY");
  if ((wayland && WaylandReachable(waylandName)) || (x11 && X11Reachable()))
    return true;
  if (!wayland && !x11)
    std::fputs("7zfm-qt: no display found (DISPLAY and WAYLAND_DISPLAY are not set).\n", stderr);
  else
  {
    std::fputs("7zfm-qt: can't connect to the display (", stderr);
    if (wayland)
      std::fprintf(stderr, "WAYLAND_DISPLAY=%s%s", waylandName, x11 ? ", " : "");
    if (x11)
      std::fprintf(stderr, "DISPLAY=%s", std::getenv("DISPLAY"));
    std::fputs(").\n", stderr);
  }
  std::fputs("7zfm-qt needs a graphical session; on a text terminal, use 7-Zip's 7zz or 7z instead.\n", stderr);
  return false;
}

// upstream ArchiveCommandLine.cpp: the program's folder, where 7z.sfx is
// looked for; the current folder until it is set
void Set_ModuleDirPrefix_From_ProgArg0(const char *s);

int main(int argc, char *argv[])
{
  if (!CheckDisplay(argc, argv))
    return 1;

  QApplication app(argc, argv);
  QApplication::setOrganizationName(QStringLiteral("7zfm-qt"));
  QApplication::setApplicationName(QStringLiteral("7zfm-qt"));
  QApplication::setApplicationVersion(QStringLiteral(Z7QT_VERSION));
  QApplication::setDesktopFileName(QStringLiteral("7zfm-qt"));

  // for the tests: the offscreen platform has no icon theme
  if (qEnvironmentVariableIsSet("Z7QT_TEST_ICONS"))
  {
    QIcon::setThemeSearchPaths({ qEnvironmentVariable("Z7QT_TEST_ICONS") });
    QIcon::setThemeName(QStringLiteral("hicolor"));
  }

  Set_ModuleDirPrefix_From_ProgArg0(QFile::encodeName(QApplication::applicationFilePath()).constData());

  // like 7zz: pick up the user's locale; file names are UTF-8
  MY_SetLocale();

  // 7-Zip's language file (data/lang): the one chosen in Options, else the
  // desktop's language; as upstream's FM.cpp and GUI.cpp do first
  LoadLangOneTime();
  LoadQtTranslations();

  if (LoadGlobalCodecs() != S_OK)
  {
    QMessageBox::critical(nullptr, QStringLiteral("7-Zip"), ToQ(LangString(IDS_Z7QT_CANNOT_LOAD_CODECS)));
    return 1;
  }

  QString start, startFormat;
  QString screenshot; // development aid: --screenshot FILE grabs the window and quits
  QStringList keys;   // with --screenshot: --keys "Ctrl+PgDown,Down,Return" replays keys first
  QStringList shellArgs;
  bool sevenZipG = false;
  // app.arguments(), but with the bytes of names that aren't UTF-8 kept in
  // 7-Zip's way, so that ToU() gives the name back
  QStringList args;
  for (int i = 0; i < argc; i++)
    args << ToQ(fs2us(FString(argv[i])));
  ReadArgsFromStdin(args);
  for (int i = 1; i < args.size(); i++)
  {
    // "7zfm-qt x archive.7z -o...": 7zG's command line (gui/GUI.cpp)
    sevenZipG = Is7zGCommand(ToU(args[i]));
    if (sevenZipG || IsShellCommand(args[i]))
    {
      // or one of the file managers' menu entries (data/menus)
      shellArgs = args.mid(i);
      break;
    }
    if (args[i] == QLatin1String("--screenshot") && i + 1 < args.size())
      screenshot = args[++i];
    else if (args[i] == QLatin1String("--keys") && i + 1 < args.size())
      keys += args[++i].split(QLatin1Char(','), Qt::SkipEmptyParts);
    else if (args[i] == QLatin1String("--select") && i + 1 < args.size())
      keys.prepend(QStringLiteral("@select:") + args[++i]);
    else if (args[i] == QLatin1String("--action") && i + 1 < args.size())
      keys.append(QStringLiteral("@action:") + args[++i]);
    else if (!start.isEmpty() && args[i].startsWith(QLatin1String("-t")))
      startFormat = args[i].mid(2);  // "archive -tFORMAT", as upstream's FM.cpp
    else if (start.isEmpty())
      start = IsNetworkUrl(args[i]) ? args[i] : AbsoluteArgPath(args[i]);
  }

  // a 7zG or menu command shows only its own dialogs, like upstream's 7zG.exe
  const bool shellMode = !shellArgs.isEmpty();
  g_StartProcesses = !shellMode && (screenshot.isEmpty() || qEnvironmentVariableIsSet("Z7QT_TEST_PROCESS"));
  std::unique_ptr<MainWindow> mainWindow;
  if (!shellMode)
    mainWindow = std::make_unique<MainWindow>();
  MainWindow *const w = mainWindow.get();
  const auto isOpened = std::make_shared<bool>(!w);
  UiHooksQt hooks(w);
  g_UiHooks = &hooks;
  if (w)
  {
    // 7zO.* temp folders left by a crashed or killed instance
    StartTempCleanup();
    w->show();
    // open the start path from the event loop: the window appears first, and
    // a slow open (or its password prompt) runs with the usual progress UI.
    // Without one, each panel reopens its last folder, like upstream.
    QTimer::singleShot(0, w, [w, start, startFormat, isOpened]() { w->OpenStartPaths(start, startFormat); *isOpened = true; });
  }

  if (!screenshot.isEmpty())
  {
    // replay keys one by one (so modal dialogs can receive them), then grab
    // the active window
    auto step = std::make_shared<std::function<void(int)>>();
    // Goes on when the start path is open and no operation is about to show
    // its progress window (or is running at all, if (isWait)), unless there is
    // a question to answer. 20 s at most: a busy machine takes longer than
    // any fixed time.
    auto next = std::make_shared<std::function<void(int, bool, int)>>();
    *next = [step, next, isOpened](int i, bool isWait, int tries) {
      const QWidget *const modal = QApplication::activeModalWidget();
      const ProgressDialog *const progress = ProgressDialog::Current();
      const bool isBusy = (!*isOpened || (progress && (isWait || !progress->isVisible())) || (isWait && FolderAccess_IsBlocked()))
          && (!modal || modal == progress);
      if (isBusy && tries < 400)
        QTimer::singleShot(50, qApp, [next, i, isWait, tries]() { (*next)(i, isWait, tries + 1); });
      else
        (*step)(i);
    };
    *step = [w, shellMode, screenshot, keys, step, next](int i) {
      if (i < keys.size())
      {
        if (keys[i].startsWith(QLatin1String("@waitsame:")))
        {
          // until the two files are the same, for 40 s at most: a copy takes
          // longer on a busy machine
          const QStringList f = keys[i].mid(10).split(QLatin1Char(';'));
          QFile a(f.value(0)), b(f.value(1));
          static int tries = 0;
          const bool same = a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly)
              && a.size() == b.size() && a.readAll() == b.readAll();
          const bool isEnd = same || ++tries >= 100;
          QTimer::singleShot(400, qApp, [step, i, isEnd]() { (*step)(isEnd ? i + 1 : i); });
          return;
        }
        if (keys[i].startsWith(QLatin1String("@spilled:")))
        {
          // how much of dragged files went to temp files
          QFile f(keys[i].mid(9));
          if (f.open(QIODevice::WriteOnly))
            f.write(QByteArray::number(DragFolder::SpilledBytes()) + '\n');
          QTimer::singleShot(0, qApp, [step, i]() { (*step)(i + 1); });
          return;
        }
        if (keys[i].startsWith(QLatin1String("@list:")))
        {
          // the list as shown: a line for the visible columns' names and one
          // for each item, selected ones with a '*', the alternative
          // selection mode's cursor with a '>'; the cells have a tab
          // after them
          QFile f(keys[i].mid(6));
          QTreeView *v = w ? w->GetPanel()->findChild<QTreeView *>() : nullptr;
          if (v && f.open(QIODevice::WriteOnly))
            for (int row = -1; row < v->model()->rowCount(); row++)
            {
              QString line = QLatin1String(w->GetPanel()->IsAltCursor(row) ? ">" : "");
              line += QLatin1String(row >= 0 && v->selectionModel()->isSelected(v->model()->index(row, 0)) ? "*" : "");
              for (int vis = 0; vis < v->header()->count(); vis++)
              {
                const int c = v->header()->logicalIndex(vis);
                if (!v->header()->isSectionHidden(c))
                  line += (row < 0 ? v->model()->headerData(c, Qt::Horizontal) : v->model()->index(row, c).data()).toString()
                      + QLatin1Char('\t');
              }
              f.write(line.toUtf8() + '\n');
            }
          QTimer::singleShot(0, qApp, [step, i]() { (*step)(i + 1); });
          return;
        }
        if (keys[i].startsWith(QLatin1String("@icons:")))
        {
          // the items with their icons' names in the theme, or sizes
          QFile f(keys[i].mid(7));
          const QAbstractItemModel *m = w ? w->GetPanel()->findChild<QTreeView *>()->model() : nullptr;
          if (m && f.open(QIODevice::WriteOnly))
            for (int row = 0; row < m->rowCount(); row++)
            {
              const QIcon icon = m->index(row, 0).data(Qt::DecorationRole).value<QIcon>();
              QString name = icon.name();
              if (name.isEmpty())
                name = icon.availableSizes().isEmpty() ? QStringLiteral("scalable")
                    : QString::number(icon.availableSizes().constFirst().width());
              f.write((m->index(row, 0).data().toString() + QLatin1Char('\t') + name.trimmed() + QLatin1Char('\n')).toUtf8());
            }
          QTimer::singleShot(0, qApp, [step, i]() { (*step)(i + 1); });
          return;
        }
        if (keys[i].startsWith(QLatin1String("@scroll")))
        {
          // @scrollend: to the end of the list; @scrolled:FILE how far it is
          QTreeView *v = w ? w->GetPanel()->findChild<QTreeView *>() : nullptr;
          QFile f(keys[i].section(QLatin1Char(':'), 1));
          if (v && keys[i] == QLatin1String("@scrollend"))
            v->verticalScrollBar()->setValue(v->verticalScrollBar()->maximum());
          else if (v && f.open(QIODevice::WriteOnly))
            f.write(QByteArray::number(v->verticalScrollBar()->value()) + '\n');
          QTimer::singleShot(0, qApp, [step, i]() { (*step)(i + 1); });
          return;
        }
        if (keys[i].startsWith(QLatin1String("@clipboard:")))
        {
          QFile f(keys[i].mid(11));
          if (f.open(QIODevice::WriteOnly))
            f.write(QGuiApplication::clipboard()->text().toUtf8());
          QTimer::singleShot(0, qApp, [step, i]() { (*step)(i + 1); });
          return;
        }
        if (keys[i].startsWith(QLatin1String("@sh:")))
        {
          // what another program does meanwhile
          QProcess::execute(QStringLiteral("/bin/sh"), { QStringLiteral("-c"), keys[i].mid(4) });
          QTimer::singleShot(0, qApp, [step, i]() { (*step)(i + 1); });
          return;
        }
        if (keys[i] == QLatin1String("@close"))
        {
          // the last step: no screenshot, the program ends by itself
          if (w)
            w->close();
          return;
        }
        if (keys[i].startsWith(QLatin1String("@sleep:")))
        {
          // whatever happens meanwhile
          QTimer::singleShot(keys[i].mid(7).toInt(), qApp, [step, i]() { (*step)(i + 1); });
          return;
        }
        if (keys[i].startsWith(QLatin1String("@busy:")))
        {
          // as on a busy machine: the next key and the timers that are due
          // meanwhile come right after each other
          QTimer::singleShot(0, qApp, [step, i]() { (*step)(i + 1); });
          QThread::msleep(keys[i].mid(6).toUInt());
          return;
        }
        if (keys[i] == QLatin1String("@closeask"))
        {
          // the next keys answer its question
          QTimer::singleShot(800, qApp, [step, i]() { (*step)(i + 1); });
          if (w)
            w->close();
          return;
        }
        // schedule the next step first: this key may open a modal dialog
        const bool isWait = keys[i] == QLatin1String("@wait");
        QTimer::singleShot(400, qApp, [next, i, isWait]() { (*next)(i + 1, isWait, 0); });
        if (keys[i].startsWith(QLatin1String("@select:")))
        {
          if (!w)
            return;
          w->GetPanel()->SelectByName(keys[i].mid(8));
          return;
        }
        if (isWait)
          return;
        if (keys[i].startsWith(QLatin1String("@button:")))
        {
          // a dialog's button or check box, by its text
          QWidget *dialog = QApplication::activeModalWidget();
          if (dialog)
            for (QAbstractButton *b : dialog->findChildren<QAbstractButton *>())
              if (b->isVisible() && b->text().remove(QLatin1Char('&')) == keys[i].mid(8))
              {
                b->click();
                break;
              }
          return;
        }
        const QString click = keys[i].section(QLatin1Char(':'), 0, 0);
        if (click == QLatin1String("@rpress") || click == QLatin1String("@rdrag"))
        {
          // the right button on the item of this name: pressed, with the menu
          // that the platform asks for then, and with @rdrag moved away
          QAbstractItemView *v = nullptr;
          for (QAbstractItemView *i : w ? w->GetPanel()->findChildren<QAbstractItemView *>() : QList<QAbstractItemView *>())
            if (!v && i->isVisible() && i->model())  // (the next one is its header)
              v = i;
          if (!v)
            return;
          QPoint pos;
          for (int row = 0; row < v->model()->rowCount(); row++)
            if (v->model()->index(row, 0).data().toString() == keys[i].section(QLatin1Char(':'), 1))
              pos = v->visualRect(v->model()->index(row, 0)).center();
          const auto send = [v](QEvent::Type type, const QPoint &p, Qt::MouseButton button, Qt::MouseButtons buttons) {
            QMouseEvent e(type, QPointF(p), v->viewport()->mapToGlobal(QPointF(p)), button, buttons, Qt::NoModifier);
            QApplication::sendEvent(v->viewport(), &e);
          };
          send(QEvent::MouseButtonPress, pos, Qt::RightButton, Qt::RightButton);
          QContextMenuEvent menu(QContextMenuEvent::Mouse, pos, v->viewport()->mapToGlobal(pos), Qt::NoModifier);
          QApplication::sendEvent(v->viewport(), &menu);
          if (click == QLatin1String("@rdrag"))
            for (int d = 5; d <= 60; d += 5)
              send(QEvent::MouseMove, pos + QPoint(d, d), Qt::NoButton, Qt::RightButton);
          send(QEvent::MouseButtonRelease, pos, Qt::RightButton, Qt::NoButton);
          return;
        }
        if (click.startsWith(QLatin1Char('@')) && click.endsWith(QLatin1String("click")))
        {
          // a mouse click on the item of this name; with no name, below the
          // items: @click: @rclick: @shift+rclick: @ctrl+rclick:
          const Qt::MouseButton button = click.endsWith(QLatin1String("rclick")) ? Qt::RightButton : Qt::LeftButton;
          const Qt::KeyboardModifiers mods = click.startsWith(QLatin1String("@shift+")) ? Qt::ShiftModifier
              : click.startsWith(QLatin1String("@ctrl+")) ? Qt::ControlModifier : Qt::NoModifier;
          const QString name = keys[i].section(QLatin1Char(':'), 1);
          for (QAbstractItemView *v : w ? w->GetPanel()->findChildren<QAbstractItemView *>() : QList<QAbstractItemView *>())
          {
            if (!v->isVisible() || !v->model())
              continue;
            QPoint pos(v->viewport()->width() / 2, v->viewport()->height() - 2);
            for (int row = 0; !name.isEmpty() && row < v->model()->rowCount(); row++)
              if (v->model()->index(row, 0).data().toString() == name)
                pos = v->visualRect(v->model()->index(row, 0)).center();
            QTest::mouseClick(v->viewport(), button, mods, pos);
            if (button == Qt::RightButton)
            {
              QContextMenuEvent e(QContextMenuEvent::Mouse, pos, v->viewport()->mapToGlobal(pos), mods);
              QApplication::sendEvent(v->viewport(), &e);
            }
            break;
          }
          return;
        }
        if (keys[i].startsWith(QLatin1String("@type:")))
        {
          QWidget *target = QApplication::focusWidget();
          if (target)
            for (const QChar ch : keys[i].mid(6))
            {
              QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(ch));
              QApplication::sendEvent(target, &press);
            }
          return;
        }
        if (keys[i].startsWith(QLatin1String("@drop:")))
        {
          // @drop:<how>|<target>|<file;file...>
          //   how: ctrl, shift, right, or hover for no drop
          //   target: a folder in the list, with "other/" before it in the
          //     other panel; none for below the items; "@window": the toolbar;
          //     "@address": the address bar
          //   files: from another program; "@selected": drags the panel's
          const QStringList parts = keys[i].mid(6).split(QLatin1Char('|'));
          if (!w || parts.size() != 3)
            return;
          const QString how = parts[0];
          QString target = parts[1];
          const bool right = how.contains(QLatin1String("right"));
          Panel *panel = w->GetPanel();
          auto mime = std::make_shared<QMimeData>();
          if (parts[2] == QLatin1String("@selected"))
          {
            mime.reset(panel->CreateDragData());
            Panel::SetDragSource(panel, right);
          }
          else
          {
            QList<QUrl> urls;
            for (const QString &f : parts[2].split(QLatin1Char(';')))
              urls << QUrl::fromLocalFile(f);
            mime->setUrls(urls);
          }
          if (!mime)
            return;
          if (target.startsWith(QLatin1String("other/")))
          {
            for (Panel *p : w->findChildren<Panel *>())
              if (p != w->GetPanel())
                panel = p;
            target.remove(0, 6);
          }
          QWidget *widget = panel;
          QPoint pos;
          if (target == QLatin1String("@window"))
            widget = w->findChild<QToolBar *>();
          else if (target == QLatin1String("@address"))
            widget = panel->findChild<QToolButton *>();
          else
            for (QAbstractItemView *v : panel->findChildren<QAbstractItemView *>())
              if (v->isVisible() && v->model())
              {
                widget = v->viewport();
                pos = QPoint(widget->width() / 2, widget->height() - 2);
                for (int row = 0; !target.isEmpty() && row < v->model()->rowCount(); row++)
                  if (v->model()->index(row, 0).data().toString() == target)
                    pos = v->visualRect(v->model()->index(row, 0)).center();
                break;
              }
          // up to the one that takes drops, as Qt looks for it
          const QPoint global = widget->mapToGlobal(pos);
          while (!widget->acceptDrops() && !widget->isWindow())
            widget = widget->parentWidget();
          // older versions of Qt don't take a QPointF for a drag, newer ones
          // warn about a QPoint
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
          const QPointF at = widget->mapFromGlobal(global);
#else
          const QPoint at = widget->mapFromGlobal(global);
#endif
          const Qt::KeyboardModifiers mods = how.contains(QLatin1String("ctrl")) ? Qt::ControlModifier
              : how.contains(QLatin1String("shift")) ? Qt::ShiftModifier : Qt::NoModifier;
          const Qt::MouseButtons buttons = right ? Qt::RightButton : Qt::LeftButton;
          const Qt::DropActions actions = Qt::CopyAction | Qt::MoveAction;
          QDragEnterEvent enter(at, actions, mime.get(), buttons, mods);
          QApplication::sendEvent(widget, &enter);
          QDragMoveEvent move(at, actions, mime.get(), buttons, mods);
          move.setAccepted(enter.isAccepted());
          QApplication::sendEvent(widget, &move);
          if (enter.isAccepted() && move.isAccepted() && !how.contains(QLatin1String("hover")))
          {
            QDropEvent drop(at, actions, mime.get(), Qt::NoButton, mods);
            QApplication::sendEvent(widget, &drop);
          }
          Panel::SetDragSource(nullptr, false);
          return;
        }
        if (keys[i].startsWith(QLatin1String("@dropmark:")))
        {
          // adds the item with the mark of a drag over it, and where it is
          QFile f(keys[i].mid(10));
          const QWidget *mark = w ? w->findChild<QWidget *>(QStringLiteral("z7qtDropMark")) : nullptr;
          if (f.open(QIODevice::Append) && mark && mark->isVisible())
          {
            const QAbstractItemView *v = qobject_cast<QAbstractItemView *>(mark->parentWidget()->parentWidget());
            const QPoint c = mark->geometry().center();
            f.write(v->indexAt(QPoint(5, c.y())).siblingAtColumn(0).data().toString().toUtf8() + ' ' + QByteArray::number(c.y()) + '\n');
          }
          return;
        }
        if (keys[i].startsWith(QLatin1String("@shift:")))
        {
          // keys while Shift is held: @shift:Down;Down
          QWidget *target = QApplication::focusWidget();
          if (!target)
            return;
          const auto send = [target](QEvent::Type type, int key, Qt::KeyboardModifiers m) {
            QKeyEvent e(type, key, m);
            QApplication::sendEvent(target, &e);
          };
          send(QEvent::KeyPress, Qt::Key_Shift, Qt::NoModifier);
          for (const QString &k : keys[i].mid(7).split(QLatin1Char(';')))
            send(QEvent::KeyPress, QKeySequence(k)[0].key(), Qt::ShiftModifier);
          send(QEvent::KeyRelease, Qt::Key_Shift, Qt::ShiftModifier);
          return;
        }
        if (keys[i].startsWith(QLatin1String("@rctrl")))
        {
          // Right Ctrl and a digit, as the keyboard sends them: @rctrl:N
          // @rctrl+shift:N
          QWidget *target = QApplication::focusWidget();
          if (!target)
            return;
          const int digit = keys[i].section(QLatin1Char(':'), 1).toInt();
          const bool shift = keys[i].startsWith(QLatin1String("@rctrl+shift"));
          const Qt::KeyboardModifiers mods = shift ? Qt::ControlModifier | Qt::ShiftModifier : Qt::ControlModifier;
          const auto send = [target](QEvent::Type type, int key, Qt::KeyboardModifiers m, quint32 code, quint32 sym) {
            QKeyEvent e(type, key, m, code, sym, 0);
            e.ignore();
            QApplication::sendEvent(target, &e);
            return e.isAccepted();
          };
          send(QEvent::KeyPress, Qt::Key_Control, Qt::NoModifier, 105, 0xffe4);
          const int key = shift ? (int)Qt::Key_Exclam : Qt::Key_0 + digit;
          const quint32 code = digit == 0 ? 19 : 9 + (quint32)digit;
          if (send(QEvent::ShortcutOverride, key, mods, code, 0))
            send(QEvent::KeyPress, key, mods, code, 0);
          send(QEvent::KeyRelease, Qt::Key_Control, mods, 105, 0xffe4);
          return;
        }
        if (keys[i].startsWith(QLatin1String("@action:")))
        {
          if (!w)
            return;
          const QString a = keys[i].mid(8);
          if (a == QLatin1String("extract")) w->GetPanel()->ExtractArchives();
          else if (a == QLatin1String("add")) w->GetPanel()->AddToArchive();
          else if (a == QLatin1String("split")) w->GetPanel()->Split();
          else if (a.startsWith(QLatin1String("hash:"))) w->GetPanel()->CalculateCrc(qstrdup(a.mid(5).toLatin1().constData()));
          else if (a == QLatin1String("benchmark")) RunBenchmark(false);
          else if (a == QLatin1String("copy")) w->OnCopy(false, false);
          else if (a == QLatin1String("move")) w->OnCopy(true, false);
          else if (a == QLatin1String("flat")) w->GetPanel()->SetFlatMode(true);
          else if (a == QLatin1String("options")) w->Options();
          else if (a == QLatin1String("tempfiles")) w->DeleteTempFiles();
          else if (a == QLatin1String("combine")) w->GetPanel()->Combine();
          else if (a.startsWith(QLatin1String("rename:"))) w->GetPanel()->RenameFocused(a.mid(7));
          else if (a.startsWith(QLatin1String("drop:"))) w->GetPanel()->DropFiles(a.mid(5).split(QLatin1Char(';')), false);
          else if (a == QLatin1String("test")) w->GetPanel()->TestArchives();
          else if (a == QLatin1String("properties")) w->GetPanel()->Properties();
          else if (a == QLatin1String("up")) w->GetPanel()->OpenParentFolder();
          else if (a.startsWith(QLatin1String("click:")))
          {
            // a visible button of the panel, by its object name
            QAbstractButton *b = w->GetPanel()->findChild<QAbstractButton *>(a.mid(6));
            if (b && b->isVisible())
              b->click();
          }
          else if (a.startsWith(QLatin1String("dnd")) && a.contains(QLatin1Char(':')))
          {
            // a drop on another program:
            //   dnd:<dir>      Dolphin (KIO's DropJob): calls the Ark DnD object
            //   dnduri:<dir>   others: they copy from the paths. These are
            //                  also written to <dir>/urls.txt
            //   dndboth:<dir>  both at once, to <dir>/uri and <dir>/ark
            const QString kind = a.section(QLatin1Char(':'), 0, 0);
            const QString dir = a.section(QLatin1Char(':'), 1);
            const bool both = kind == QLatin1String("dndboth");
            std::unique_ptr<QMimeData> mime(w->GetPanel()->CreateDragData());
            // nothing may be extracted before the drop
            if (!mime || w->GetPanel()->DragItemsExtracted())
              return;
            if (both || kind == QLatin1String("dnduri"))
            {
              const QString to = both ? dir + QLatin1String("/uri") : dir;
              QStringList files;
              for (const QUrl &u : mime->urls())
                files << u.toLocalFile();
              QFile list(to + QLatin1String("/urls.txt"));
              if (list.open(QIODevice::WriteOnly))
                for (const QString &f : files)
                  list.write(f.toUtf8() + '\n');
              list.close();
              w->GetPanel()->DragWasDropped();
              if (!files.isEmpty())
                QProcess::startDetached(QStringLiteral("cp"),
                    QStringList({QStringLiteral("-a"), QStringLiteral("--")}) + files + QStringList(to));
            }
            if ((both || kind == QLatin1String("dnd"))
                && mime->hasFormat(QLatin1String(DndExtract::ServiceMimeType())))
            {
              QDBusMessage m = QDBusMessage::createMethodCall(
                  QString::fromUtf8(mime->data(QLatin1String(DndExtract::ServiceMimeType()))),
                  QString::fromUtf8(mime->data(QLatin1String(DndExtract::PathMimeType()))),
                  QStringLiteral("org.kde.ark.DndExtract"), QStringLiteral("extractSelectedFilesTo"));
              m.setArguments({both ? dir + QLatin1String("/ark") : dir});
              QDBusConnection::sessionBus().asyncCall(m);
            }
          }
          return;
        }
        const QKeySequence seq(keys[i]);
        if (!seq.isEmpty())
        {
          const QKeyCombination kc = seq[0];
          // keys go to the active modal dialog if there is one
          QWidget *target = nullptr;
          if (QMenu *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget()))
            target = menu;
          else if (QWidget *modal = QApplication::activeModalWidget())
            target = modal->focusWidget() ? modal->focusWidget() : modal;
          else if (w && !QApplication::activeWindow())
          {
            // offscreen, nothing activates the main window again after a
            // dialog closes, and its menu shortcuts need it active
            w->activateWindow();
            QCoreApplication::processEvents();
          }
          if (!target)
            target = QApplication::focusWidget() ? QApplication::focusWidget() : w;
          if (!target)
            target = QApplication::activeWindow();
          if (!target)
            return;
          // QTest goes through shortcut processing like a real key press
          QTest::keyClick(target, kc.key(), kc.keyboardModifiers());
        }
        return;
      }
      // an open menu, else a dialog, else the main window
      QWidget *top = QApplication::activePopupWidget();
      if (!top)
        top = QApplication::activeModalWidget();
      if (!top)
        top = w ? static_cast<QWidget *>(w) : QApplication::activeWindow();
      if (top)
        top->grab().save(screenshot);
      // and the text of an open dialog, for tests to check messages; the
      // main window's (its notice bar) goes to .main.txt
      if (top)
      {
        QFile f(screenshot + (top != w ? QStringLiteral(".txt") : QStringLiteral(".main.txt")));
        if (f.open(QIODevice::WriteOnly))
        {
          for (const QLabel *l : top->findChildren<QLabel *>())
            if (l->isVisible() && !l->text().isEmpty())
              f.write((l->text() + QLatin1Char('\n')).toUtf8());
          // the errors' list
          for (const QPlainTextEdit *e : top->findChildren<QPlainTextEdit *>())
            if (e->isVisible())
              f.write((e->toPlainText() + QLatin1Char('\n')).toUtf8());
          // a properties or checksum list
          for (const QTreeWidget *t : top->findChildren<QTreeWidget *>())
            for (int row = 0; t->isVisible() && row < t->topLevelItemCount(); row++)
              f.write((t->topLevelItem(row)->text(0) + QLatin1String(": ")
                  + t->topLevelItem(row)->text(1) + QLatin1Char('\n')).toUtf8());
          // a file dialog's filters
          if (const QFileDialog *fd = qobject_cast<const QFileDialog *>(top))
            f.write((fd->nameFilters().join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8());
          // how the toolbar shows its buttons
          for (const QToolBar *tb : top->findChildren<QToolBar *>())
            if (tb->isVisible())
              f.write(QStringLiteral("toolbar: %1 %2\n").arg(tb->iconSize().width() >= 48 ? QStringLiteral("large") : QStringLiteral("normal"),
                  tb->toolButtonStyle() == Qt::ToolButtonIconOnly ? QStringLiteral("icons") : QStringLiteral("text")).toUtf8());
          // then the buttons' (Qt's own standard buttons among them)
          for (const QAbstractButton *b : top->findChildren<QAbstractButton *>())
            if (b->isVisible() && !b->text().isEmpty())
              f.write((b->text() + QLatin1String(b->isEnabled() ? "\n" : " (disabled)\n")).toUtf8());
          // and a menu's commands
          if (const QMenu *menu = qobject_cast<const QMenu *>(top))
            for (const QAction *act : menu->actions())
              if (act->isVisible() && !act->isSeparator())
                f.write((act->text() + QLatin1String(act->isChecked() ? " (checked)" : "")
                    + QLatin1String(act->isEnabled() ? "\n" : " (disabled)\n")).toUtf8());
        }
      }
      // a menu command's dialog runs its own event loop: leave from inside it
      if (shellMode)
        std::_Exit(0);
      QApplication::exit(0);
    };
    QTimer::singleShot(300, qApp, [next]() { (*next)(0, false, 0); });
  }
  if (shellMode)
  {
    int exitCode = 0;
    if (sevenZipG)
    {
      UStringVector commandStrings;
      for (const QString &a : shellArgs)
        commandStrings.Add(ToU(a));
      exitCode = Run7zG(commandStrings);
    }
    else
      RunShellCommand(shellArgs, exitCode);
    g_UiHooks = nullptr;
    FreeGlobalCodecs();
    return exitCode;
  }
  const int exitCode = app.exec();
  DragFolder::Unmount();
  // as upstream's FM.cpp: libraries of codecs have to go before their static
  // data does, and the archives that they opened before them
  mainWindow.reset();
  FreeGlobalCodecs();
  return exitCode;
}
