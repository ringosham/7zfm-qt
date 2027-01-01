// Network.cpp -- see Network.h.

#include "Network.h"

#include "DndExtract.h"
#include "FolderModel.h"
#include "LangIds.h"
#include "UiLang.h"
#include "WsDiscovery.h"

#include <QApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrl>

#include <algorithm>

namespace {

struct CScheme
{
  const char *Kio;
  const char *Gvfs;
  const char *Service;  // in DNS-SD
};

const CScheme kSchemes[] =
{
  { "smb", "smb", "_smb._tcp" },
  { "sftp", "sftp", "_sftp-ssh._tcp" },
  { "fish", "sftp", nullptr },
  { "ftp", "ftp", "_ftp._tcp" },
  { "nfs", "nfs", "_nfs._tcp" },
  { "webdav", "dav", "_webdav._tcp" },
  { "webdavs", "davs", "_webdavs._tcp" }
};

const CScheme *FindScheme(const QString &scheme)
{
  for (const CScheme &s : kSchemes)
    if (scheme == QLatin1String(s.Kio) || scheme == QLatin1String(s.Gvfs))
      return &s;
  return nullptr;
}

// Runs the event loop until (loop) is told to quit. Without the user's
// events, and with the panels' folders left alone, as while an operation runs.
void Wait(QEventLoop &loop)
{
  QApplication::setOverrideCursor(Qt::WaitCursor);
  FolderAccess_Block();
  loop.exec(QEventLoop::ExcludeUserInputEvents);
  FolderAccess_Unblock();
  QApplication::restoreOverrideCursor();
}

QString WithSlash(const QString &path)
{
  return path.endsWith(QLatin1Char('/')) || !QFileInfo(path).isDir() ? path : path + QLatin1Char('/');
}

// GLib's command-line tool; false: (output) is the error, empty if there is
// no GVfs here that could do it
bool RunGio(const QStringList &args, QString &output)
{
  QProcess p;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
  p.setProcessEnvironment(env);
  p.setStandardInputFile(QProcess::nullDevice());  // it can't ask for a password
  QEventLoop loop;
  QObject::connect(&p, &QProcess::finished, &loop, &QEventLoop::quit);
  QObject::connect(&p, &QProcess::errorOccurred, &loop, [&](QProcess::ProcessError e) {
    if (e == QProcess::FailedToStart)
      loop.quit();
  });
  QTimer::singleShot(60 * 1000, &p, &QProcess::kill);
  p.start(QStringLiteral("gio"), args);
  if (p.state() != QProcess::NotRunning)
    Wait(loop);
  if (p.error() == QProcess::FailedToStart)
  {
    output.clear();
    return false;
  }
  if (p.exitStatus() != QProcess::NormalExit)
  {
    output = QStringLiteral("gio: ") + p.errorString();
    return false;
  }
  const bool ok = p.exitCode() == 0;
  output = QString::fromUtf8(ok ? p.readAllStandardOutput() : p.readAllStandardError()).trimmed();
  if (!ok)
  {
    // What it says itself without GVfs, or without its part for this kind of
    // address (the last argument). A server's own error has more before it:
    // "Failed to mount Windows share: Operation not supported"
    const QString text = QString(output).replace(QChar(0x2019), QLatin1Char('\''));
    for (const char *s : { "volume doesn't implement mount", "Operation not supported", "The specified location is not supported" })
      if (text == QLatin1String("gio: ") + args.last() + QLatin1String(": ") + QLatin1String(s))
        output.clear();
  }
  return ok;
}

QString GvfsUrl(QUrl url)
{
  // (a command line is no secret)
  url.setPassword(QString());
  if (const CScheme *s = FindScheme(url.scheme()))
    url.setScheme(QLatin1String(s->Gvfs));
  return url.toString(QUrl::FullyEncoded);
}

// Empty: (error) is as RunGio()'s, or (isMounted) GVfs has the server but no
// local path for it
QString GvfsLocalPath(const QUrl &url, QString &error, bool &isMounted)
{
  const QString address = GvfsUrl(url);
  // fails too if it is mounted already
  QString info;
  isMounted = RunGio({ QStringLiteral("mount"), address }, error);
  if (!RunGio({ QStringLiteral("info"), address }, info))
  {
    if (isMounted)
      error = info;
    isMounted = false;
    return QString();
  }
  static const QRegularExpression re(QStringLiteral("^local path: (/.*)$"), QRegularExpression::MultilineOption);
  const QString path = re.match(info).captured(1);
  isMounted = true;
  error.clear();
  return QFileInfo::exists(path) ? path : QString();
}

}

bool IsNetworkUrl(const QString &text)
{
  static const QRegularExpression re(QStringLiteral("^([A-Za-z]+)://[^/]"));
  const QRegularExpressionMatch m = re.match(text);
  return m.hasMatch() && FindScheme(m.captured(1).toLower());
}

QString MountNetworkUrl(const QString &text, QString &error, bool &isServer)
{
  isServer = false;
  QUrl url(text);
  const CScheme *scheme = FindScheme(url.scheme());
  if (!url.isValid() || !scheme)
  {
    error = url.errorString();
    return QString();
  }
  url.setScheme(QLatin1String(scheme->Kio));
  bool isMissing = false;
  FolderAccess_Block();
  QString path = KioFuseLocalPath(url, error, &isMissing);
  FolderAccess_Unblock();
  if (isMissing)
  {
    bool isMounted = false;
    path = GvfsLocalPath(url, error, isMounted);
    isServer = path.isEmpty() && isMounted && scheme == &kSchemes[0] && url.path().size() <= 1;
    // neither of them, or only GVfs without its FUSE part
    if (path.isEmpty() && error.isEmpty())
      error = UiString(IDS_Z7QT_NEED_KIO_FUSE);
  }
  return path.isEmpty() ? path : WithSlash(path);
}

bool FindNetworkShares(const QString &url, QList<CFoundPlace> &places, QString &error)
{
  QString text;
  if (!RunGio({ QStringLiteral("list"), QStringLiteral("-u"), GvfsUrl(QUrl(url)) }, text))
  {
    error = text.isEmpty() ? UiString(IDS_Z7QT_NEED_KIO_FUSE) : text;
    return false;
  }
  for (const QString &line : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
  {
    const QUrl share(line);
    const QString name = share.path().section(QLatin1Char('/'), -1, -1, QString::SectionSkipEmpty);
    if (!name.isEmpty())
      places.append({ name, line });
  }
  return true;
}

// ---------- Avahi ----------

namespace {

const char * const kAvahi = "org.freedesktop.Avahi";
const int kAvahiWaitMs = 3000;

class CAvahiSearch : public QObject
{
  Q_OBJECT
public:
  QList<CFoundPlace> Places;
  void Run();
private slots:
  void ItemNew(int iface, int protocol, const QString &name, const QString &type, const QString &domain, uint flags);
  void AllForNow() { Done(); }
private:
  QEventLoop _loop;
  QSet<QString> _seen;
  int _numWaiting = 0;  // services being looked for, servers being resolved
  bool _byName = false;
  void Done() { if (--_numWaiting <= 0) _loop.quit(); }
  void Add(const QDBusMessage &m);
};

// whether programs find the .local names
bool AreLocalNamesKnown()
{
  QFile f(QStringLiteral("/etc/nsswitch.conf"));
  if (!f.open(QIODevice::ReadOnly))
    return false;
  for (const QByteArray &line : f.readAll().split('\n'))
    if (line.trimmed().startsWith("hosts:"))
      return line.contains("mdns");
  return false;
}

void CAvahiSearch::Run()
{
  QDBusConnection bus = QDBusConnection::systemBus();
  const auto server = [&bus](const char *method, const QVariantList &args) {
    QDBusMessage m = QDBusMessage::createMethodCall(QLatin1String(kAvahi), QStringLiteral("/"),
        QStringLiteral("org.freedesktop.Avahi.Server"), QLatin1String(method));
    m.setArguments(args);
    return bus.asyncCall(m, kAvahiWaitMs);
  };
  // this can start it, and Qt misses the signals of one that has just started
  {
    QDBusPendingCallWatcher watcher(server("GetAPIVersion", {}));
    if (!watcher.isFinished())
    {
      connect(&watcher, &QDBusPendingCallWatcher::finished, &_loop, &QEventLoop::quit);
      Wait(_loop);
    }
    if (watcher.isError())
      return;  // many systems don't run it
  }

  _byName = AreLocalNamesKnown();
  // for any path, as a browser's first signals can come before its reply
  const QString browser = QStringLiteral("org.freedesktop.Avahi.ServiceBrowser");
  bus.connect(QLatin1String(kAvahi), QString(), browser, QStringLiteral("ItemNew"),
      this, SLOT(ItemNew(int,int,QString,QString,QString,uint)));
  bus.connect(QLatin1String(kAvahi), QString(), browser, QStringLiteral("AllForNow"), this, SLOT(AllForNow()));
  QStringList browsers;
  for (const CScheme &s : kSchemes)
  {
    if (!s.Service)
      continue;
    _numWaiting++;
    // on any interface, with any protocol
    auto *watcher = new QDBusPendingCallWatcher(
        server("ServiceBrowserNew", { -1, -1, QLatin1String(s.Service), QString(), 0u }), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, &browsers, watcher]() {
      const QDBusPendingReply<QDBusObjectPath> reply = *watcher;
      if (reply.isError())
        Done();
      else
        browsers << reply.value().path();
    });
  }
  QTimer::singleShot(kAvahiWaitMs, &_loop, &QEventLoop::quit);
  Wait(_loop);
  for (const QString &path : browsers)
    bus.send(QDBusMessage::createMethodCall(QLatin1String(kAvahi), path, browser, QStringLiteral("Free")));
}

void CAvahiSearch::ItemNew(int iface, int protocol, const QString &name, const QString &type, const QString &domain, uint)
{
  // once for each network interface and protocol
  const QString key = name + QLatin1Char('\n') + type + QLatin1Char('\n') + domain;
  if (_seen.contains(key))
    return;
  _seen.insert(key);
  _numWaiting++;
  QDBusMessage m = QDBusMessage::createMethodCall(QLatin1String(kAvahi), QStringLiteral("/"),
      QStringLiteral("org.freedesktop.Avahi.Server"), QStringLiteral("ResolveService"));
  // an address that is used needs to be an IPv4 one: IPv6's are often only
  // for one interface
  m.setArguments({ iface, protocol, name, type, domain, _byName ? -1 : 0, 0u });
  auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::systemBus().asyncCall(m, kAvahiWaitMs), this);
  connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]() {
    if (!watcher->isError())
      Add(watcher->reply());
    Done();
  });
}

// ResolveService()'s: interface, protocol, name, type, domain, host,
// protocol, address, port, TXT, flags
void CAvahiSearch::Add(const QDBusMessage &m)
{
  const QVariantList a = m.arguments();
  if (a.size() < 10)
    return;
  const QString name = a[2].toString(), type = a[3].toString();
  for (const CScheme &s : kSchemes)
  {
    if (!s.Service || type != QLatin1String(s.Service))
      continue;
    QUrl url;
    url.setScheme(QLatin1String(s.Kio));
    url.setHost(a[_byName ? 5 : 7].toString());
    if (url.host().isEmpty())
      return;
    static const QHash<QString, int> kPorts = { { "smb", 445 }, { "sftp", 22 }, { "ftp", 21 }, { "nfs", 2049 },
        { "webdav", 80 }, { "webdavs", 443 } };
    const int port = a[8].toInt();
    if (port > 0 && port != kPorts.value(url.scheme()))
      url.setPort(port);
    QString path;
    for (const QByteArray &txt : qdbus_cast<QList<QByteArray>>(a[9]))
      if (txt.startsWith("path="))
        path = QString::fromUtf8(txt.mid(5));
    url.setPath(path.startsWith(QLatin1Char('/')) ? path : QLatin1Char('/') + path);
    Places.append({ name + QLatin1String(" (") + url.scheme() + QLatin1Char(')'), url.toString(QUrl::FullyEncoded) });
  }
}

}

QList<CFoundPlace> FindNetworkServers()
{
  // both at once
  WsDiscovery computers;
  CAvahiSearch search;
  search.Run();
  if (!computers.IsFinished())
  {
    QEventLoop loop;
    QObject::connect(&computers, &WsDiscovery::Finished, &loop, &QEventLoop::quit);
    Wait(loop);
  }
  QList<CFoundPlace> places = search.Places;
  for (const WsDiscovery::CComputer &c : computers.Computers())
  {
    const CFoundPlace place = { c.Name + QLatin1String(" (smb)"), QStringLiteral("smb://") + c.Host + QLatin1Char('/') };
    // many servers answer both
    const bool isKnown = std::any_of(places.cbegin(), places.cend(), [&](const CFoundPlace &p) {
      return p.Url == place.Url || p.Name.compare(place.Name, Qt::CaseInsensitive) == 0; });
    if (!isKnown)
      places.append(place);
  }
  std::sort(places.begin(), places.end(), [](const CFoundPlace &a, const CFoundPlace &b) {
    return QString::localeAwareCompare(a.Name, b.Name) < 0; });
  return places;
}

#include "Network.moc"
