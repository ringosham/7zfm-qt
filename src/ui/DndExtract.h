// DndExtract.h -- the D-Bus side of dragging out of an archive.
//
// KIO's DropJob (Dolphin, the Plasma desktop) shows a Copy/Move/Link menu for
// every drop of URLs. Ark avoids the menu with a small protocol: the drag
// carries a D-Bus service name and object path, and the drop target calls
// org.kde.ark.DndExtract.extractSelectedFilesTo(destination) instead of
// handling the URLs. 7zfm-qt exports the same object, so a drop out of an
// archive is a plain copy, as in 7zFM. Other drop targets still use the URLs.

// The destination may be a network folder that Dolphin shows by its address
// (smb://, sftp:// ...). KioFuseLocalPath gets a local path for it.

#pragma once

#include <QObject>
#include <QString>

class QDBusError;
class QUrl;

// whether there is no such service, or it can't be started
bool IsServiceMissing(const QDBusError &error);

// The path where KDE's kio-fuse shows (url), a folder; it is started if
// needed. Waits for the server, with the window blocked: anything may have
// happened to the caller's objects meanwhile. Empty: (error) says why not.
// With (isMissing), which tells whether there is a kio-fuse at all, (url) can
// be a file too.
QString KioFuseLocalPath(const QUrl &url, QString &error, bool *isMissing = nullptr);
// has KDE's file managers list (url) again: they can't watch a network
// folder, and kio-fuse doesn't tell them about new files
void NotifyKdeFilesAdded(const QUrl &url);

class DndExtract : public QObject
{
  Q_OBJECT
  Q_CLASSINFO("D-Bus Interface", "org.kde.ark.DndExtract")
public:
  static const char *ServiceMimeType() { return "application/x-kde-ark-dndextract-service"; }
  static const char *PathMimeType() { return "application/x-kde-ark-dndextract-path"; }

  explicit DndExtract(QObject *parent);
  bool IsRegistered() const { return !_path.isEmpty(); }
  QString Service() const;
  QString Path() const { return _path; }

public slots:
  // returns at once (the caller waits for the reply); the copy is queued
  Q_SCRIPTABLE void extractSelectedFilesTo(const QString &path);

signals:
  void ExtractRequested(const QString &path);

private:
  QString _path;
};
