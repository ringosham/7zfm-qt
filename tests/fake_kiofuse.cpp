// fake_kiofuse.cpp -- stands in for KDE's kio-fuse in run_gui.sh:
// org.kde.KIOFuse.VFS.mountUrl(smb://server/share/X) is $FAKE_KIOFUSE_ROOT/X,
// anything else an error. The session bus starts it (a .service file).

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVirtualObject>
#include <QTimer>
#include <QUrl>

class Vfs : public QDBusVirtualObject
{
public:
  QString introspect(const QString &) const override { return QString(); }
  bool handleMessage(const QDBusMessage &m, const QDBusConnection &bus) override
  {
    if (m.interface() != QLatin1String("org.kde.KIOFuse.VFS") || m.member() != QLatin1String("mountUrl"))
      return false;
    const QUrl url(m.arguments().value(0).toString());
    if (url.scheme() == QLatin1String("smb") && url.host() == QLatin1String("server")
        && url.path().startsWith(QLatin1String("/share/")))
      bus.send(m.createReply(qEnvironmentVariable("FAKE_KIOFUSE_ROOT") + url.path().mid(6)));
    else
      bus.send(m.createErrorReply(QStringLiteral("org.kde.KIOFuse.VFS.Error.CannotMount"),
          QStringLiteral("KIOFuse failed to mount ") + url.toString()));
    return true;
  }
};

int main(int argc, char **argv)
{
  QCoreApplication app(argc, argv);
  Vfs vfs;
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.registerVirtualObject(QStringLiteral("/org/kde/KIOFuse"), &vfs)
      || !bus.registerService(QStringLiteral("org.kde.KIOFuse")))
    return 1;
  QTimer::singleShot(60 * 1000, &app, &QCoreApplication::quit);
  return app.exec();
}
