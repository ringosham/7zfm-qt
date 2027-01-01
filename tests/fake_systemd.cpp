// fake_systemd.cpp -- stands in for the user's systemd in run_gui.sh: writes
// each call to $FAKE_SYSTEMD_LOG, as "<method> <unit> <property>=<value>...".

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QFile>
#include <QTimer>

class Manager : public QDBusVirtualObject
{
public:
  QString introspect(const QString &) const override { return QString(); }
  bool handleMessage(const QDBusMessage &m, const QDBusConnection &bus) override
  {
    if (m.interface() != QLatin1String("org.freedesktop.systemd1.Manager"))
      return false;
    QString line = m.member() + QLatin1Char(' ') + m.arguments().value(0).toString();
    const QDBusArgument props = m.arguments().value(2).value<QDBusArgument>();
    props.beginArray();
    while (!props.atEnd())
    {
      QString name;
      QDBusVariant value;
      props.beginStructure();
      props >> name >> value;
      props.endStructure();
      line += QLatin1Char(' ') + name + QLatin1Char('=') + value.variant().toString();
    }
    props.endArray();
    QFile f(qEnvironmentVariable("FAKE_SYSTEMD_LOG"));
    if (f.open(QIODevice::Append))
      f.write(line.toUtf8() + '\n');
    if (m.member() == QLatin1String("StartTransientUnit"))
      bus.send(m.createReply(QVariant::fromValue(QDBusObjectPath(QStringLiteral("/org/freedesktop/systemd1/job/1")))));
    else
      bus.send(m.createReply());
    return true;
  }
};

int main(int argc, char **argv)
{
  QCoreApplication app(argc, argv);
  Manager manager;
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.registerVirtualObject(QStringLiteral("/org/freedesktop/systemd1"), &manager)
      || !bus.registerService(QStringLiteral("org.freedesktop.systemd1")))
    return 1;
  QTimer::singleShot(60 * 1000, &app, &QCoreApplication::quit);
  return app.exec();
}
