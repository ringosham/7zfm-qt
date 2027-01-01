// Priority.cpp -- upstream calls SetPriorityClass(). On Linux a user may lower
// a process's priority (nice) but not raise it again, and it has no effect
// between programs that are in different control groups, as a desktop's are.
// So the process gets a systemd scope of its own, whose share of the
// processor (CPUWeight) goes both ways.

#include "Priority.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVariant>

#include <dirent.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <unistd.h>

// systemd's a(sv) and a(sa(sv))
struct CUnitProperty { QString Name; QDBusVariant Value; };
struct CAuxUnit { QString Name; QList<CUnitProperty> Properties; };
Q_DECLARE_METATYPE(CUnitProperty)
Q_DECLARE_METATYPE(CAuxUnit)

static QDBusArgument &operator<<(QDBusArgument &a, const CUnitProperty &p)
{
  a.beginStructure();
  a << p.Name << p.Value;
  a.endStructure();
  return a;
}

static const QDBusArgument &operator>>(const QDBusArgument &a, CUnitProperty &p)
{
  a.beginStructure();
  a >> p.Name >> p.Value;
  a.endStructure();
  return a;
}

static QDBusArgument &operator<<(QDBusArgument &a, const CAuxUnit &u)
{
  a.beginStructure();
  a << u.Name << u.Properties;
  a.endStructure();
  return a;
}

static const QDBusArgument &operator>>(const QDBusArgument &a, CAuxUnit &u)
{
  a.beginStructure();
  a >> u.Name >> u.Properties;
  a.endStructure();
  return a;
}

static const char * const kSystemd = "org.freedesktop.systemd1";

static bool HasSystemd()
{
  const QDBusConnection bus = QDBusConnection::sessionBus();
  return bus.isConnected() && bus.interface()->isServiceRegistered(QLatin1String(kSystemd));
}

// the nice value the program was started with
static int StartNice()
{
  static const int value = getpriority(PRIO_PROCESS, 0);
  return value;
}

// whether it can be had again
static bool CanRaiseNice()
{
  struct rlimit r;
  return geteuid() == 0
      || (getrlimit(RLIMIT_NICE, &r) == 0
        && (r.rlim_cur == RLIM_INFINITY || (int)r.rlim_cur >= 20 - StartNice()));
}

bool CanSetBackgroundPriority()
{
  static const bool can = HasSystemd() || CanRaiseNice();
  return can;
}

static void SetNice(int value)
{
  // it is each thread's own; new ones start with that of the one they're from
  DIR *dir = opendir("/proc/self/task");
  if (!dir)
    return;
  while (const struct dirent *de = readdir(dir))
    if (const int id = atoi(de->d_name))
      setpriority(PRIO_PROCESS, (id_t)id, value);
  closedir(dir);
}

void SetBackgroundPriority(bool background)
{
  if (!HasSystemd())
  {
    SetNice(background ? 19 : StartNice());
    return;
  }
  qDBusRegisterMetaType<CUnitProperty>();
  qDBusRegisterMetaType<QList<CUnitProperty>>();
  qDBusRegisterMetaType<CAuxUnit>();
  qDBusRegisterMetaType<QList<CAuxUnit>>();

  // the name that desktops expect of an application's unit ('-' is "\x2d")
  const QString unit = QStringLiteral("app-7zfm\\x2dqt-%1.scope").arg(getpid());
  const qulonglong weight = background ? 1 : 100;  // 100 is the default
  QList<CUnitProperty> props = {
      { QStringLiteral("CPUWeight"), QDBusVariant(weight) },
      { QStringLiteral("IOWeight"), QDBusVariant(weight) } };

  static bool hasUnit = false;
  QDBusMessage m = QDBusMessage::createMethodCall(QLatin1String(kSystemd),
      QStringLiteral("/org/freedesktop/systemd1"), QStringLiteral("org.freedesktop.systemd1.Manager"),
      hasUnit ? QStringLiteral("SetUnitProperties") : QStringLiteral("StartTransientUnit"));
  if (hasUnit)
    m.setArguments({ unit, true, QVariant::fromValue(props) });
  else
  {
    // next to the other programs' units: weights are among those of one slice
    props.append({ QStringLiteral("Slice"), QDBusVariant(QStringLiteral("app.slice")) });
    props.append({ QStringLiteral("Description"), QDBusVariant(QStringLiteral("7zfm-qt")) });
    props.append({ QStringLiteral("PIDs"), QDBusVariant(QVariant::fromValue(QList<uint>{ (uint)getpid() })) });
    m.setArguments({ unit, QStringLiteral("fail"), QVariant::fromValue(props), QVariant::fromValue(QList<CAuxUnit>()) });
    hasUnit = true;
  }
  QDBusConnection::sessionBus().asyncCall(m);
}
