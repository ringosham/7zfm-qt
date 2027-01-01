// IconProvider.h -- desktop-theme icons by file name, cached per extension
// (upstream uses the Windows system image list).

#ifndef Z7QT_ICON_PROVIDER_H
#define Z7QT_ICON_PROVIDER_H

#include "Common/MyString.h"

#include <QHash>
#include <QIcon>
#include <QMimeDatabase>

class IconProvider
{
public:
  QIcon Folder();
  QIcon ForFile(const QString &name);
  QIcon ForDevice();
  // "Show real file icons", for what is on disk: of the file's contents if
  // its name doesn't tell, and a launcher's or a folder's own
  QIcon ForPath(const UString &path, const QString &name, bool isFolder);
  // base with the theme's link emblem in the bottom-right corner, as Dolphin
  // draws symbolic links (upstream gets the shortcut arrow from the shell)
  QIcon WithLinkEmblem(const QIcon &base);
private:
  QIcon ForMimeType(const QMimeType &mt);

  QMimeDatabase _db;
  QHash<QString, QIcon> _byExt;
  QIcon _folder;
  QIcon _file;
  QIcon _linkEmblem;
  QHash<qint64, QIcon> _linked;  // base cacheKey -> icon with the emblem
};

IconProvider &GetIconProvider();

#endif
