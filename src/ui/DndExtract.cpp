// DndExtract.cpp -- see DndExtract.h.

#include "DndExtract.h"

#include <QApplication>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QEventLoop>
#include <QFileInfo>
#include <QUrl>

// whether there is no such service, or it can't be started
static bool IsServiceMissing(const QDBusError &error)
{
  const QString name = error.name();
  return error.type() == QDBusError::ServiceUnknown
      || error.type() == QDBusError::Disconnected
      || name == QLatin1String("org.freedesktop.DBus.Error.NameHasNoOwner")  // dbus-broker's
      || name.startsWith(QLatin1String("org.freedesktop.DBus.Error.Spawn."))
      || name.startsWith(QLatin1String("org.freedesktop.systemd1."));
}

QString KioFuseLocalPath(const QUrl &url, QString &error, bool *isMissing)
{
  // long enough to type a password, which KDE asks for if it has none
  const int kTimeoutMs = 120 * 1000;
  QDBusMessage m = QDBusMessage::createMethodCall(QStringLiteral("org.kde.KIOFuse"),
      QStringLiteral("/org/kde/KIOFuse"), QStringLiteral("org.kde.KIOFuse.VFS"),
      QStringLiteral("mountUrl"));
  m.setArguments({url.toString(QUrl::FullyEncoded)});
  QDBusPendingCallWatcher watcher(QDBusConnection::sessionBus().asyncCall(m, kTimeoutMs));
  if (!watcher.isFinished())
  {
    QEventLoop loop;
    QObject::connect(&watcher, &QDBusPendingCallWatcher::finished, &loop, &QEventLoop::quit);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    QApplication::restoreOverrideCursor();
  }
  const QDBusPendingReply<QString> reply = watcher;
  if (reply.isError())
  {
    error = QStringLiteral("kio-fuse: ") + reply.error().message();
    if (isMissing)
      *isMissing = IsServiceMissing(reply.error());
    return QString();
  }
  const QString path = reply.value();
  if (!path.startsWith(QLatin1Char('/')) || !(isMissing ? QFileInfo::exists(path) : QFileInfo(path).isDir()))
  {
    error = QStringLiteral("kio-fuse: ") + path;
    return QString();
  }
  return path;
}

void NotifyKdeFilesAdded(const QUrl &url)
{
  // as KIO's OrgKdeKDirNotifyInterface::emitFilesAdded
  QDBusMessage m = QDBusMessage::createSignal(QStringLiteral("/"),
      QStringLiteral("org.kde.KDirNotify"), QStringLiteral("FilesAdded"));
  m.setArguments({url.toString()});
  QDBusConnection::sessionBus().send(m);
}

DndExtract::DndExtract(QObject *parent): QObject(parent)
{
  static int counter = 0;
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.isConnected())
    return;
  const QString path = QStringLiteral("/DndExtract/%1").arg(++counter);
  if (bus.registerObject(path, this, QDBusConnection::ExportScriptableSlots))
    _path = path;
}

QString DndExtract::Service() const
{
  return QDBusConnection::sessionBus().baseService();
}

void DndExtract::extractSelectedFilesTo(const QString &path)
{
  emit ExtractRequested(path);
}
