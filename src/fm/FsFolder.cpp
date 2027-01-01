// FsFolder.cpp -- POSIX file-system folder.

#include "FsFolder.h"

#include "Common/ComTry.h"
#include "Common/StringConvert.h"
#include "Windows/PropVariant.h"
#include "Windows/TimeUtils.h"

#include "7zip/PropID.h"

#include "RootFolder.h"
#include "UserNames.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <vector>

using namespace NWindows;

namespace NFsFolder {

static const PROPID kProps[] =
{
  kpidName,
  kpidSize,
  kpidMTime,
  kpidCTime,
  kpidChangeTime,
  kpidATime,
  kpidPosixAttrib,
  kpidUser,
  kpidGroup,
  kpidLinks,
  kpidSymLink,
  kpidINode,
  kpidComment,
  kpidNumSubDirs,
  kpidNumSubFiles,
  kpidPrefix  // the last one: only in the flat view
};

static HRESULT ErrnoToHRESULT(int e)
{
  return e ? HRESULT_FROM_WIN32((DWORD)e) : E_FAIL;
}

bool FillItem(int dirFd, const char *name, CItem &item)
{
  struct statx sx;
  if (statx(dirFd, name, AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT,
      STATX_BASIC_STATS | STATX_BTIME, &sx) != 0)
    return false;
  item.Name = name;
  item.UName = fs2us(item.Name);
  item.Size = sx.stx_size;
  item.INode = sx.stx_ino;
  item.Mode = sx.stx_mode;
  item.NumLinks = sx.stx_nlink;
  item.Uid = sx.stx_uid;
  item.Gid = sx.stx_gid;
  item.MTime.tv_sec = sx.stx_mtime.tv_sec; item.MTime.tv_nsec = sx.stx_mtime.tv_nsec;
  item.ATime.tv_sec = sx.stx_atime.tv_sec; item.ATime.tv_nsec = sx.stx_atime.tv_nsec;
  item.ChangeTime.tv_sec = sx.stx_ctime.tv_sec; item.ChangeTime.tv_nsec = sx.stx_ctime.tv_nsec;
  item.BirthTime_Defined = (sx.stx_mask & STATX_BTIME) != 0;
  item.BirthTime.tv_sec = sx.stx_btime.tv_sec; item.BirthTime.tv_nsec = sx.stx_btime.tv_nsec;
  item.IsLink = S_ISLNK(item.Mode);
  item.IsDir = S_ISDIR(item.Mode);
  if (item.IsLink)
  {
    struct stat st;
    if (fstatat(dirFd, name, &st, 0) == 0)
      item.IsDir = S_ISDIR(st.st_mode);
  }
  if (item.IsDir)
    item.Size = 0;
  return true;
}

static bool GetDirMTime(const FString &path, timespec &t)
{
  struct stat st;
  if (stat(path, &st) != 0)
    return false;
  t = st.st_mtim;
  return true;
}

HRESULT CFsFolder::Init(const FString &path)
{
  _path = path;
  if (_path.IsEmpty() || _path.Back() != '/')
    _path.Add_Char('/');
  struct stat st;
  if (stat(_path, &st) != 0)
    return ErrnoToHRESULT(errno);
  if (!S_ISDIR(st.st_mode))
    return E_INVALIDARG;
  _dirMTime = st.st_mtim;
  return S_OK;
}

CFsFolder::~CFsFolder()
{
  if (_notifyFd >= 0)
    close(_notifyFd);
}

static const uint32_t kNotifyMask =
    IN_CREATE | IN_DELETE | IN_MOVE | IN_ATTRIB | IN_MODIFY | IN_CLOSE_WRITE
    | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;

// Linux reports no changes made on a server by others (NFS, SMB); there, or
// with no inotify instances left, only the folder's own time tells.
void CFsFolder::StartNotify()
{
  if (_notifyFd < 0)
    _notifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (_notifyFd < 0)
    return;
  // the same watch again if (_path) is still the same folder
  const int watch = inotify_add_watch(_notifyFd, _path, kNotifyMask);
  if (_notifyWatch >= 0 && _notifyWatch != watch)
    inotify_rm_watch(_notifyFd, _notifyWatch);
  _notifyWatch = watch;
}

// takes what has been reported so far
bool CFsFolder::ReadNotify()
{
  bool changed = false;
  if (_notifyFd < 0)
    return changed;
  alignas(struct inotify_event) char buf[16 << 10];
  for (;;)
  {
    const ssize_t size = read(_notifyFd, buf, sizeof(buf));
    if (size <= 0)
      return changed;
    for (const char *p = buf; p < buf + size;)
    {
      const struct inotify_event *e = (const struct inotify_event *)(const void *)p;
      if (e->wd == _notifyWatch || (e->mask & IN_Q_OVERFLOW))
      {
        changed = true;
        if (e->mask & IN_IGNORED)
          _notifyWatch = -1;
      }
      else if (_isTree)
        changed = true;  // in a folder below
      p += sizeof(struct inotify_event) + e->len;
    }
  }
}

struct CFsFolder::CLoad
{
  std::deque<CItem> Items;
  std::deque<CPrefix> Prefixes;
  std::unordered_map<std::string, CItem> Stats;
  CLoadProgress Progress;
  unsigned NumSteps = 0;
};

// Automatic refresh reads the flat view's whole tree again, so only one of a
// size that takes a moment; a watch for each of its folders also takes some of
// the user's limited number.
static const unsigned kNumWatchedFoldersMax = 1000;
static const unsigned kNumWatchedItemsMax = 50000;

// upstream LoadSubItems(): a folder's items, then in the flat view those of
// each of its folders. Not what links point to, which may be a folder above.
HRESULT CFsFolder::LoadDir(CLoad &load, int parent)
{
  const FString relPrefix = parent < 0 ? FString() : load.Prefixes[(unsigned)parent].Name;
  const FString path = _path + relPrefix;
  if (parent >= 0 && _notifyFd >= 0)
  {
    // before it is read, so that no change is missed
    if (load.Prefixes.size() > kNumWatchedFoldersMax || load.Items.size() > kNumWatchedItemsMax)
    {
      close(_notifyFd);
      _notifyFd = _notifyWatch = -1;
    }
    else
      inotify_add_watch(_notifyFd, path, kNotifyMask);
  }
  DIR *dir = opendir(path);
  if (!dir)
    return ErrnoToHRESULT(errno);
  const int fd = dirfd(dir);
  const size_t firstFolder = load.Prefixes.size();
  HRESULT res = S_OK;
  for (;;)
  {
    if (load.Progress && (load.NumSteps++ & 0xFF) == 0)
    {
      res = load.Progress(path, load.Items.size());
      if (res != S_OK)
        break;
    }
    const struct dirent *de = readdir(dir);
    if (!de)
      break;
    const char *n = de->d_name;
    if (n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0)))
      continue;
    CItem item;
    if (!FillItem(fd, n, item))
    {
      // keep entries we cannot stat (e.g. permission denied in a sticky dir)
      item = CItem();
      item.Name = n;
      item.UName = fs2us(item.Name);
      item.Size = 0; item.INode = de->d_ino; item.Mode = 0; item.NumLinks = 0;
      item.Uid = 0; item.Gid = 0;
      item.MTime = item.ATime = item.ChangeTime = item.BirthTime = timespec();
      item.BirthTime_Defined = false;
      item.IsDir = (de->d_type == DT_DIR);
      item.IsLink = (de->d_type == DT_LNK);
    }
    item.Parent = parent;
    if (item.IsDir && !load.Stats.empty())
    {
      const auto old = load.Stats.find((relPrefix + item.Name).Ptr());
      if (old != load.Stats.end() && old->second.INode == item.INode
          && old->second.MTime.tv_sec == item.MTime.tv_sec
          && old->second.MTime.tv_nsec == item.MTime.tv_nsec)
      {
        item.Size = old->second.Size;
        item.NumFolders = old->second.NumFolders;
        item.NumFiles = old->second.NumFiles;
        item.FolderStat_Defined = true;
      }
    }
    if (_flatMode && item.IsDir && !item.IsLink)
    {
      load.Prefixes.emplace_back();
      CPrefix &prefix = load.Prefixes.back();
      prefix.Name = relPrefix + item.Name;
      prefix.Name.Add_Char('/');
      prefix.UName = fs2us(prefix.Name);
    }
    load.Items.push_back(item);
  }
  closedir(dir);
  RINOK(res)
  const size_t lastFolder = load.Prefixes.size();
  for (size_t i = firstFolder; i < lastFolder; i++)
    // as upstream, a folder that can't be read has no items here
    if (LoadDir(load, (int)i) == E_ABORT)
      return E_ABORT;
  return S_OK;
}

HRESULT CFsFolder::LoadItemsWithProgress(const CLoadProgress &progress)
{
  CLoad load;
  load.Progress = progress;
  // the sizes of folders are calculated on request, so a refresh that nobody
  // asked for doesn't drop them
  if (_keepStats)
    for (const CItem &item : _items)
      if (item.FolderStat_Defined)
        load.Stats.emplace(GetRelPath(item).Ptr(), item);
  _keepStats = false;

  // without the watches for the folders below
  if ((_isTree || _flatMode) && _notifyFd >= 0)
  {
    close(_notifyFd);
    _notifyFd = _notifyWatch = -1;
  }
  _isTree = _flatMode;
  StartNotify();
  ReadNotify();
  GetDirMTime(_path, _dirMTime);
  _isGone = false;
  const HRESULT res = LoadDir(load, -1);
  if (res == E_ABORT)
    return res;
  _isBigTree = _isTree
      && (load.Prefixes.size() > kNumWatchedFoldersMax || load.Items.size() > kNumWatchedItemsMax);
  _commentsAreLoaded = false;
  _items.clear();
  _prefixes.clear();
  if (res != S_OK)
  {
    // one that only can't be read hasn't changed until its time does
    timespec t;
    _isGone = !GetDirMTime(_path, t);
    return res;
  }
  _items.swap(load.Items);
  _prefixes.swap(load.Prefixes);
  return S_OK;
}

Z7_COM7F_IMF(CFsFolder::LoadItems())
{
  COM_TRY_BEGIN
  return LoadItemsWithProgress(CLoadProgress());
  COM_TRY_END
}

Z7_COM7F_IMF(CFsFolder::SetFlatMode(Int32 flatMode))
{
  _flatMode = flatMode != 0;
  return S_OK;
}

FString CFsFolder::GetRelPath(const CItem &item) const
{
  return item.Parent < 0 ? item.Name : _prefixes[(unsigned)item.Parent].Name + item.Name;
}

Z7_COM7F_IMF(CFsFolder::GetNumberOfItems(UInt32 *numItems))
{
  *numItems = (UInt32)_items.size();
  return S_OK;
}

static void SetTime(NCOM::CPropVariant &prop, const timespec &ts)
{
  if (ts.tv_sec == 0 && ts.tv_nsec == 0)
    return;
  FILETIME ft;
  unsigned ns100;
  FiTime_To_FILETIME_ns100(ts, ft, ns100);
  prop.SetAsTimeFrom_FT_Prec_Ns100(ft, k_PropVar_TimePrec_1ns, ns100);
}

Z7_COM7F_IMF(CFsFolder::GetProperty(UInt32 index, PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NCOM::CPropVariant prop;
  if (index >= _items.size())
    return E_INVALIDARG;
  const CItem &item = _items[index];
  switch (propID)
  {
    case kpidIsDir: prop = item.IsDir; break;
    case kpidName: prop = item.UName; break;
    case kpidSize: if (!item.IsDir || item.FolderStat_Defined) prop = item.Size; break;
    case kpidMTime: SetTime(prop, item.MTime); break;
    case kpidATime: SetTime(prop, item.ATime); break;
    case kpidChangeTime: SetTime(prop, item.ChangeTime); break;
    case kpidCTime: if (item.BirthTime_Defined) SetTime(prop, item.BirthTime); break;
    case kpidPosixAttrib: if (item.Mode) prop = (UInt32)item.Mode; break;
    case kpidUser: if (item.Mode) prop = GetUserName(item.Uid); break;
    case kpidGroup: if (item.Mode) prop = GetGroupName(item.Gid); break;
    case kpidLinks: if (item.NumLinks) prop = (UInt32)item.NumLinks; break;
    case kpidINode: prop = item.INode; break;
    case kpidNumSubDirs: if (item.FolderStat_Defined) prop = item.NumFolders; break;
    case kpidNumSubFiles: if (item.FolderStat_Defined) prop = item.NumFiles; break;
    case kpidComment:
    {
      // as upstream, only those of this folder's own items
      if (item.Parent >= 0)
        break;
      if (!_commentsAreLoaded)
        _comments.Load(_path);
      _commentsAreLoaded = true;
      UString comment;
      if (_comments.Get(item.Name, comment))
        prop = comment;
      break;
    }
    case kpidPrefix: if (item.Parent >= 0) prop = _prefixes[(unsigned)item.Parent].UName; break;
    case kpidSymLink:
      if (item.IsLink)
      {
        char buf[4096];
        const ssize_t n = readlink(_path + GetRelPath(item), buf, sizeof(buf) - 1);
        if (n > 0)
        {
          buf[n] = 0;
          prop = fs2us(FString(buf));
        }
      }
      break;
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CFsFolder::GetItemName(UInt32 index, const wchar_t **name, unsigned *len))
{
  if (index >= _items.size())
    return E_INVALIDARG;
  const UString &s = _items[index].UName;
  *name = s.Ptr();
  *len = s.Len();
  return S_OK;
}

Z7_COM7F_IMF(CFsFolder::GetItemPrefix(UInt32 index, const wchar_t **name, unsigned *len))
{
  *name = L"";
  *len = 0;
  if (index >= _items.size())
    return E_INVALIDARG;
  const int parent = _items[index].Parent;
  if (parent >= 0)
  {
    const UString &s = _prefixes[(unsigned)parent].UName;
    *name = s.Ptr();
    *len = s.Len();
  }
  return S_OK;
}

Z7_COM7F_IMF2(UInt64, CFsFolder::GetItemSize(UInt32 index))
{
  if (index >= _items.size())
    return 0;
  return _items[index].Size;
}

static HRESULT MakeFolder(const FString &path, IFolderFolder **resultFolder)
{
  CFsFolder *spec = new CFsFolder;
  CMyComPtr<IFolderFolder> f = spec;
  RINOK(spec->Init(path))
  *resultFolder = f.Detach();
  return S_OK;
}

Z7_COM7F_IMF(CFsFolder::BindToFolder(UInt32 index, IFolderFolder **resultFolder))
{
  *resultFolder = NULL;
  if (index >= _items.size())
    return E_INVALIDARG;
  const CItem &item = _items[index];
  if (!item.IsDir)
    return E_INVALIDARG;
  return MakeFolder(_path + GetRelPath(item), resultFolder);
}

Z7_COM7F_IMF(CFsFolder::BindToFolder(const wchar_t *name, IFolderFolder **resultFolder))
{
  *resultFolder = NULL;
  const FString n = us2fs(name);
  if (!n.IsEmpty() && n[0] == '/')
    return MakeFolder(n, resultFolder);
  return MakeFolder(_path + n, resultFolder);
}

Z7_COM7F_IMF(CFsFolder::BindToParentFolder(IFolderFolder **resultFolder))
{
  *resultFolder = NULL;
  if (_path.Len() <= 1)
  {
    // "/" -> the "Computer" root, like a drive root goes to CFSDrives upstream.
    CRootFolder *rootSpec = new CRootFolder;
    CMyComPtr<IFolderFolder> root = rootSpec;
    rootSpec->Init();
    *resultFolder = root.Detach();
    return S_OK;
  }
  FString parent = _path;
  parent.DeleteBack();
  const int pos = parent.ReverseFind_PathSepar();
  if (pos < 0)
    return S_OK;
  parent.DeleteFrom((unsigned)pos + 1);
  return MakeFolder(parent, resultFolder);
}

Z7_COM7F_IMF(CFsFolder::GetNumberOfProperties(UInt32 *numProperties))
{
  *numProperties = Z7_ARRAY_SIZE(kProps) - (_flatMode ? 0 : 1);
  return S_OK;
}

Z7_COM7F_IMF(CFsFolder::GetPropertyInfo(UInt32 index, BSTR *name, PROPID *propID, VARTYPE *varType))
{
  if (index >= Z7_ARRAY_SIZE(kProps))
    return E_INVALIDARG;
  *propID = kProps[index];
  *varType = k7z_PROPID_To_VARTYPE[(unsigned)*propID];
  *name = NULL;
  return S_OK;
}

Z7_COM7F_IMF(CFsFolder::GetFolderProperty(PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NCOM::CPropVariant prop;
  switch (propID)
  {
    case kpidType: prop = "FSFolder"; break;
    case kpidPath: prop = fs2us(_path); break;
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CFsFolder::Clone(IFolderFolder **resultFolder))
{
  return MakeFolder(_path, resultFolder);
}

Z7_COM7F_IMF(CFsFolder::WasChanged(Int32 *wasChanged))
{
  bool changed = ReadNotify();
  timespec t;
  if (!GetDirMTime(_path, t))
  {
    if (!_isGone)
      changed = true;
    _isGone = true;
  }
  else if (_isGone || t.tv_sec != _dirMTime.tv_sec || t.tv_nsec != _dirMTime.tv_nsec)
    changed = true;
  if (_isBigTree && !_isGone)
    changed = false;
  _keepStats = changed;
  *wasChanged = changed ? 1 : 0;
  return S_OK;
}

// upstream CFsFolderStat. Links in the folder count as themselves, not as what
// they point to. (progress) gets the size so far. What can't be read is left
// out and its error returned, with the rest counted.
Z7_COM7F_IMF(CFsFolder::CalcItemFullSize(UInt32 index, IProgress *progress))
{
  COM_TRY_BEGIN
  if (index >= _items.size())
    return S_OK;
  CItem &item = _items[index];
  if (!item.IsDir)
    return S_OK;
  UInt64 size = 0, numFolders = 0, numFiles = 0;
  HRESULT error = S_OK;
  std::vector<std::string> dirs;
  dirs.push_back(std::string((_path + GetRelPath(item)).Ptr()) + '/');
  unsigned num = 0;
  while (!dirs.empty())
  {
    const std::string path = std::move(dirs.back());
    dirs.pop_back();
    DIR *dir = opendir(path.c_str());
    if (!dir)
    {
      if (error == S_OK)
        error = ErrnoToHRESULT(errno);
      continue;
    }
    HRESULT res = S_OK;
    for (;;)
    {
      if (progress && (num++ & 0xFF) == 0)
      {
        res = progress->SetCompleted(&size);
        if (res != S_OK)
          break;
      }
      errno = 0;
      const struct dirent *de = readdir(dir);
      if (!de)
      {
        if (errno != 0 && error == S_OK)
          error = ErrnoToHRESULT(errno);
        break;
      }
      const char *n = de->d_name;
      if (n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0)))
        continue;
      struct stat st;
      if (fstatat(dirfd(dir), n, &st, AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT) != 0)
      {
        // not one deleted meanwhile
        if (errno != ENOENT && error == S_OK)
          error = ErrnoToHRESULT(errno);
        continue;
      }
      if (S_ISDIR(st.st_mode))
      {
        numFolders++;
        dirs.push_back(path + n + '/');
      }
      else
      {
        numFiles++;
        size += (UInt64)st.st_size;
      }
    }
    closedir(dir);
    RINOK(res)
  }
  item.Size = size;
  item.NumFolders = numFolders;
  item.NumFiles = numFiles;
  item.FolderStat_Defined = true;
  return error;
  COM_TRY_END
}

}
