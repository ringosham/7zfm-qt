// IconProvider.cpp

#include "IconProvider.h"

#include "QtConv.h"

#include <QApplication>
#include <QFile>
#include <QIconEngine>
#include <QPainter>
#include <QStandardPaths>
#include <QStyle>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

// paints the emblem over the base at every size, so HiDPI and the list's
// icon-size setting both get crisp overlays
class EmblemIconEngine : public QIconEngine
{
  QIcon _base, _emblem;
public:
  EmblemIconEngine(const QIcon &base, const QIcon &emblem): _base(base), _emblem(emblem) {}
  QIconEngine *clone() const override { return new EmblemIconEngine(_base, _emblem); }
  QString iconName() override { return _base.name(); }
  QSize actualSize(const QSize &size, QIcon::Mode mode, QIcon::State state) override
    { return _base.actualSize(size, mode, state); }
  void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override
  {
    _base.paint(painter, rect, Qt::AlignCenter, mode, state);
    // KIconUtils::addOverlay: a quarter of the icon below 32 px, a third above
    const int side = rect.width() < 32 ? rect.width() / 2 : rect.width() / 3;
    const QRect er(rect.right() + 1 - side, rect.bottom() + 1 - side, side, side);
    _emblem.paint(painter, er, Qt::AlignCenter, mode, state);
  }
  QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override
    { return scaledPixmap(size, mode, state, 1.0); }
  QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override
  {
    QPixmap pm(size * scale);
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(scale);
    QPainter p(&pm);
    paint(&p, QRect(QPoint(0, 0), size), mode, state);
    return pm;
  }
};

}

IconProvider &GetIconProvider()
{
  static IconProvider p;
  return p;
}

QIcon IconProvider::Folder()
{
  if (_folder.isNull())
    _folder = QIcon::fromTheme(QStringLiteral("folder"), qApp->style()->standardIcon(QStyle::SP_DirIcon));
  return _folder;
}

QIcon IconProvider::ForDevice()
{
  return QIcon::fromTheme(QStringLiteral("drive-harddisk"), qApp->style()->standardIcon(QStyle::SP_DriveHDIcon));
}

QIcon IconProvider::WithLinkEmblem(const QIcon &base)
{
  if (_linkEmblem.isNull())
  {
    _linkEmblem = QIcon::fromTheme(QStringLiteral("emblem-symbolic-link"));
    if (_linkEmblem.isNull())
      _linkEmblem = qApp->style()->standardIcon(QStyle::SP_FileLinkIcon);
  }
  auto it = _linked.constFind(base.cacheKey());
  if (it != _linked.constEnd())
    return *it;
  const QIcon icon(new EmblemIconEngine(base, _linkEmblem));
  _linked.insert(base.cacheKey(), icon);
  return icon;
}

QIcon IconProvider::ForFile(const QString &name)
{
  const int dot = name.lastIndexOf(QLatin1Char('.'));
  const QString ext = dot > 0 ? name.mid(dot + 1).toLower() : QString();
  auto it = _byExt.constFind(ext);
  if (it != _byExt.constEnd())
    return *it;
  QIcon icon;
  if (!ext.isEmpty())
  {
    const QMimeType mt = _db.mimeTypeForFile(name, QMimeDatabase::MatchExtension);
    icon = ForMimeType(mt);
  }
  if (icon.isNull())
  {
    if (_file.isNull())
      _file = QIcon::fromTheme(QStringLiteral("text-x-generic"), qApp->style()->standardIcon(QStyle::SP_FileIcon));
    icon = _file;
  }
  _byExt.insert(ext, icon);
  return icon;
}

QIcon IconProvider::ForMimeType(const QMimeType &mt)
{
  if (!mt.isValid() || mt.isDefault())
    return QIcon();
  const QIcon icon = QIcon::fromTheme(mt.iconName());
  return icon.isNull() ? QIcon::fromTheme(mt.genericIconName()) : icon;
}

// a file with data to read. Nothing else is opened: a pipe or a device can
// block or do something, and /proc's files say that they are empty.
static bool IsRegular(const QByteArray &path)
{
  struct stat st;
  return stat(path.constData(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size != 0;
}

static bool OpenRegular(QFile &f, const QByteArray &path)
{
  if (!IsRegular(path))
    return false;
  const int fd = open(path.constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0)
    return false;
  if (f.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
    return true;
  close(fd);
  return false;
}

static QIcon IconOfPicture(const QByteArray &path)
{
  const QIcon icon = IsRegular(path) ? QIcon(QFile::decodeName(path)) : QIcon();
  // (an SVG that can't be drawn isn't null, and has no sizes either way)
  return icon.pixmap(16, 16).isNull() ? QIcon() : icon;
}

// the icon that a launcher (.desktop) or a folder's .directory file names
static QIcon IconOfDesktopFile(const QByteArray &path)
{
  QFile f;
  if (!OpenRegular(f, path))
    return QIcon();
  bool inGroup = false;
  for (const QByteArray &l : f.read(1 << 16).split('\n'))
  {
    const QByteArray line = l.trimmed();
    if (line.startsWith('['))
      inGroup = line == "[Desktop Entry]";
    const int eq = line.indexOf('=');
    if (!inGroup || eq < 0 || line.left(eq).trimmed() != "Icon")
      continue;
    const QByteArray icon = line.mid(eq + 1).trimmed();
    // a picture's path, in .directory also from the folder, or a name
    const QByteArray file = icon.startsWith("./") ? path.left(path.lastIndexOf('/') + 1) + icon.mid(2) : icon;
    if (!file.startsWith('/'))
      return QIcon::fromTheme(QString::fromUtf8(icon));
    return IconOfPicture(file);
  }
  return QIcon();
}

// as file managers show the user's own folders
static QIcon IconOfUserFolder(const QString &path)
{
  static const struct { QStandardPaths::StandardLocation Location; const char *Icon; } kFolders[] =
  {
    { QStandardPaths::HomeLocation, "user-home" },  // first: the others are it if not set
    { QStandardPaths::DesktopLocation, "user-desktop" },
    { QStandardPaths::DocumentsLocation, "folder-documents" },
    { QStandardPaths::DownloadLocation, "folder-download" },
    { QStandardPaths::MusicLocation, "folder-music" },
    { QStandardPaths::PicturesLocation, "folder-pictures" },
    { QStandardPaths::MoviesLocation, "folder-videos" },
    { QStandardPaths::TemplatesLocation, "folder-templates" },
    { QStandardPaths::PublicShareLocation, "folder-publicshare" }
  };
  for (const auto &k : kFolders)
    if (QStandardPaths::writableLocation(k.Location) == path)
      return QIcon::fromTheme(QLatin1String(k.Icon));
  return QIcon();
}

QIcon IconProvider::ForPath(const UString &pathU, const QString &name, bool isFolder)
{
  const QByteArray path(us2fs(pathU).Ptr());
  QIcon icon;
  if (isFolder)
  {
    icon = IconOfDesktopFile(path + "/.directory");
    if (icon.isNull())
      icon = IconOfUserFolder(ToQ(pathU));
    return icon.isNull() ? Folder() : icon;
  }
  if (name.endsWith(QLatin1String(".desktop"), Qt::CaseInsensitive))
    icon = IconOfDesktopFile(path);
  else if (name.endsWith(QLatin1String(".ico"), Qt::CaseInsensitive))
    icon = IconOfPicture(path);
  if (icon.isNull())
  {
    QFile f;
    // (it reads the file only if the name isn't enough)
    icon = OpenRegular(f, path) ? ForMimeType(_db.mimeTypeForFileNameAndData(name, &f)) : QIcon();
  }
  return icon.isNull() ? ForFile(name) : icon;
}
