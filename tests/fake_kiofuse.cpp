// fake_kiofuse.cpp -- stands in for KDE's kio-fuse in run_gui.sh:
// org.kde.KIOFuse.VFS.mountUrl(smb://server/share/X) is $FAKE_KIOFUSE_ROOT/X,
// and smb://server/ that folder, anything else an error. The session bus
// starts it (a .service file).
//
// With the argument "avahi" it is Avahi instead, with three services: NAS with
// SMB and a WebDAV server on port 8080, and one that can't be resolved.

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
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
        && (url.path().startsWith(QLatin1String("/share/")) || url.path() == QLatin1String("/")))
      bus.send(m.createReply(qEnvironmentVariable("FAKE_KIOFUSE_ROOT") + url.path().mid(6)));
    else
      bus.send(m.createErrorReply(QStringLiteral("org.kde.KIOFuse.VFS.Error.CannotMount"),
          QStringLiteral("KIOFuse failed to mount ") + url.toString()));
    return true;
  }
};

class Avahi : public QDBusVirtualObject
{
  int _numBrowsers = 0;
public:
  QString introspect(const QString &) const override { return QString(); }
  bool handleMessage(const QDBusMessage &m, const QDBusConnection &bus) override
  {
    const QVariantList a = m.arguments();
    if (m.member() == QLatin1String("ServiceBrowserNew"))
    {
      const QString path = QStringLiteral("/Client1/ServiceBrowser%1").arg(++_numBrowsers);
      const QString type = a.value(2).toString();
      const auto send = [&](const char *signal, const QVariantList &args) {
        QDBusMessage s = QDBusMessage::createSignal(path, QStringLiteral("org.freedesktop.Avahi.ServiceBrowser"), QLatin1String(signal));
        s.setArguments(args);
        bus.send(s);
      };
      // the first signals come before the reply, and a service once for each
      // network interface
      for (int i = 2; i < 4; i++)
        for (const char *name : { "NAS", "Gone" })
          if (type == QLatin1String("_smb._tcp") || (type == QLatin1String("_webdav._tcp") && *name == 'N'))
            send("ItemNew", { i, 0, QLatin1String(name), type, QStringLiteral("local"), 0u });
      bus.send(m.createReply(QVariant::fromValue(QDBusObjectPath(path))));
      send("AllForNow", {});
    }
    else if (m.member() == QLatin1String("ResolveService"))
    {
      const bool isSmb = a.value(3).toString() == QLatin1String("_smb._tcp");
      if (a.value(2).toString() == QLatin1String("Gone"))
        bus.send(m.createErrorReply(QStringLiteral("org.freedesktop.Avahi.TimeoutError"), QStringLiteral("Timeout reached")));
      else
        bus.send(m.createReply({ a[0], a[1], a[2], a[3], a[4], QStringLiteral("server"), 0, QStringLiteral("server"),
            QVariant::fromValue(ushort(isSmb ? 445 : 8080)),
            QVariant::fromValue(QList<QByteArray>{ "x=1", isSmb ? "" : "path=/dav dir" }), 0u }));
    }
    else if (m.isReplyRequired())
      bus.send(m.createReply(0x201u));  // GetAPIVersion
    return true;
  }
};

int main(int argc, char **argv)
{
  QCoreApplication app(argc, argv);
  if (app.arguments().value(1) == QLatin1String("avahi"))
  {
    Avahi avahi;
    qDBusRegisterMetaType<QList<QByteArray>>();
    // (the tests have one bus for both)
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.registerVirtualObject(QStringLiteral("/"), &avahi)
        || !bus.registerService(QStringLiteral("org.freedesktop.Avahi")))
      return 1;
    QTimer::singleShot(60 * 1000, &app, &QCoreApplication::quit);
    return app.exec();
  }
  Vfs vfs;
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.registerVirtualObject(QStringLiteral("/org/kde/KIOFuse"), &vfs)
      || !bus.registerService(QStringLiteral("org.kde.KIOFuse")))
    return 1;
  QTimer::singleShot(60 * 1000, &app, &QCoreApplication::quit);
  return app.exec();
}
