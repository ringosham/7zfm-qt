// Trash.cpp -- QFile::moveToTrash(), and the same for names that aren't
// UTF-8, which a QString can't hold.

#include "Trash.h"

#include "Windows/FileDir.h"

#include <QByteArray>
#include <QFile>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// a folder of the user's own, made if it isn't there
static bool MakePrivateDir(const QByteArray &dir)
{
  if (mkdir(dir.constData(), 0700) != 0 && errno != EEXIST)
    return false;
  struct stat st;
  return lstat(dir.constData(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid();
}

static bool GetMountId(const QByteArray &path, unsigned long long &id)
{
#ifdef STATX_MNT_ID
  struct statx sx;
  if (statx(AT_FDCWD, path.constData(), AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT, STATX_MNT_ID, &sx) != 0
      || (sx.stx_mask & STATX_MNT_ID) == 0)
    return false;
  id = sx.stx_mnt_id;
  return true;
#else
  (void)path; (void)id;
  return false;
#endif
}

// the folder above, "/" for one in the root folder
static QByteArray ParentDir(const QByteArray &path)
{
  return path.left(qMax((qsizetype)1, path.lastIndexOf('/')));
}

// The trash for (path), which is on the home folder's file system or on
// another volume. (infoPath) is what its .trashinfo file calls the path.
static QByteArray GetTrashDir(const QByteArray &path, QByteArray &infoPath)
{
  const QByteArray parent = ParentDir(path);
  struct stat st, stTrash;
  if (stat(parent.constData(), &st) != 0)
    return QByteArray();

  QByteArray data = qgetenv("XDG_DATA_HOME");
  if (!data.startsWith('/'))
  {
    data = qgetenv("HOME");
    if (!data.startsWith('/'))
      return QByteArray();
    data += "/.local/share";
  }
  NWindows::NFile::NDir::CreateComplexDir(FString(data.constData()));
  const QByteArray home = data + "/Trash";
  infoPath = path;
  if (MakePrivateDir(home) && stat(home.constData(), &stTrash) == 0 && stTrash.st_dev == st.st_dev)
    return home;

  // the top folder of the volume
  QByteArray top = parent;
  unsigned long long id, idUp;
  if (!GetMountId(top, id))
    return QByteArray();
  while (top != "/" && GetMountId(ParentDir(top), idUp) && idUp == id)
    top = ParentDir(top);
  const QByteArray prefix = top == "/" ? top : top + '/';
  infoPath = path.mid(prefix.size());

  const QByteArray uid = QByteArray::number((uint)getuid());
  const QByteArray shared = prefix + ".Trash";
  if (lstat(shared.constData(), &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & S_ISVTX)
      && MakePrivateDir(shared + '/' + uid))
    return shared + '/' + uid;
  const QByteArray own = prefix + ".Trash-" + uid;
  return MakePrivateDir(own) ? own : QByteArray();
}

static bool RenameNoReplace(const QByteArray &from, const QByteArray &to)
{
  if (renameat2(AT_FDCWD, from.constData(), AT_FDCWD, to.constData(), RENAME_NOREPLACE) == 0)
    return true;
  // not every file system has it
  struct stat st;
  return (errno == EINVAL || errno == ENOSYS)
      && lstat(to.constData(), &st) != 0 && errno == ENOENT
      && rename(from.constData(), to.constData()) == 0;
}

static bool MoveBytesToTrash(const QByteArray &path)
{
  QByteArray infoPath;
  const QByteArray dir = GetTrashDir(path, infoPath);
  if (dir.isEmpty() || !MakePrivateDir(dir + "/files") || !MakePrivateDir(dir + "/info"))
    return false;

  QByteArray info = "[Trash Info]\nPath=" + infoPath.toPercentEncoding("/") + "\nDeletionDate=";
  {
    const time_t now = time(NULL);
    struct tm t;
    char s[32];
    if (!localtime_r(&now, &t) || strftime(s, sizeof(s), "%Y-%m-%dT%H:%M:%S", &t) == 0)
      return false;
    info += s;
    info += '\n';
  }

  // the .trashinfo file reserves the name; the longest leaves room for it
  const QByteArray name = path.mid(path.lastIndexOf('/') + 1).left(230);
  for (unsigned i = 1; i < 10000; i++)
  {
    const QByteArray inTrash = i == 1 ? name : name + '.' + QByteArray::number(i);
    const QByteArray infoFile = dir + "/info/" + inTrash + ".trashinfo";
    const int fd = open(infoFile.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
    {
      if (errno == EEXIST)
        continue;
      return false;
    }
    const bool written = write(fd, info.constData(), (size_t)info.size()) == (ssize_t)info.size();
    if (close(fd) == 0 && written)
    {
      if (RenameNoReplace(path, dir + "/files/" + inTrash))
        return true;
      // a file there that has lost its .trashinfo
      struct stat st;
      if (lstat((dir + "/files/" + inTrash).constData(), &st) == 0)
      {
        unlink(infoFile.constData());
        continue;
      }
    }
    unlink(infoFile.constData());
    return false;
  }
  return false;
}

bool MoveToTrash(const FString &path)
{
  const QByteArray bytes(path.Ptr(), (qsizetype)path.Len());
  const QString name = QFile::decodeName(bytes);
  if (QFile::encodeName(name) == bytes)
    return QFile::moveToTrash(name);
  return MoveBytesToTrash(bytes);
}
