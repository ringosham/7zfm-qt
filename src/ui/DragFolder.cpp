// DragFolder.cpp -- see DragFolder.h

#include "DragFolder.h"

#define FUSE_USE_VERSION 312
#include <fuse.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QMetaObject>
#include <QStandardPaths>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace DragFolder {

typedef std::chrono::steady_clock CClock;
typedef unsigned long long UInt64;

static const size_t kChunk = 1 << 18;
static const UInt64 kAhead = 8 << 20;     // extracted before it is read
static const UInt64 kBehind = 4 << 20;    // kept after it was read: reads come out of order
static const UInt64 kSmall = 1 << 20;     // such files are kept after they were read
static const UInt64 kKeep = 64 << 20;     // kept in memory, in all
static const std::chrono::seconds kIdleTime(3);
// for a file that is half extracted and that nothing reads any more. Longer:
// the program may ask the user whether to replace a file
static const std::chrono::seconds kAbandonTime(15);
// A copy counts as ended when nothing was read for this long, though some
// files are left: the file manager may be asking whether to replace a file, but
// it doesn't tell when the copy was cancelled.
static const std::chrono::minutes kPauseTime(10);

struct CTemp
{
  int Fd;
  explicit CTemp(int fd): Fd(fd) {}
  ~CTemp() { close(Fd); }
};

// A file's content, on its way from the archive to the program that reads it.
struct CFile
{
  enum EState { kPending, kProducing, kDone, kFailed };
  EState State = kPending;
  UInt64 Base = 0;        // [Base, End) is here: in Chunks, or in Temp
  UInt64 End = 0;
  UInt64 MaxRead = 0;     // up to where it was asked for
  std::deque<std::vector<char>> Chunks;   // kChunk each, but the last
  std::shared_ptr<CTemp> Temp;            // holds it from TempBase on
  UInt64 TempBase = 0;
  int NumReaders = 0;
  int NumWaiting = 0;
  bool ToTemp = false;    // read in a way that needs all of it
  bool WasRead = false;   // to the end, once, or as far as possible
  bool Skip = false;      // its reader needs what is gone: start over
};

struct CDrag
{
  std::vector<Item> Items;
  std::vector<std::vector<int>> Children;     // of folders
  std::vector<int> Top;
  std::unordered_map<std::string, int> Paths;
  std::string Files;
  std::function<void(int)> Serve;
  bool AllItems = false;    // Items is complete
  bool InFiles = false;     // extracted to the folder Files
  bool Failed = false;      // stopped, or can't be extracted
  bool HasJob = false;
  std::unordered_map<int, CFile> Contents;
  size_t NumUnread = 0;     // files, once they are known
  std::unordered_set<std::string> ReadFiles;    // if InFiles
  bool IsCopied = false;    // dropped on a program that copies from here
  bool Direct = false;      // the program has us extract to its folder
  bool Used = false;        // by other programs
  std::deque<int> Wanted;
  std::deque<int> Kept;     // extracted files that are in memory
  UInt64 KeptSize = 0;
  CClock::time_point LastUse = CClock::now();
};

// never freed: FUSE's threads may still use it when the program ends
struct CShared
{
  std::mutex Mutex;
  std::condition_variable Changed;
  std::unordered_map<int, std::shared_ptr<CDrag>> Drags;
  int LastId = 0;
  int NumOpen = 0;
  bool Used = false;
  bool Closing = false;
  CClock::time_point LastUse;
  UInt64 Spilled = 0;
  fuse *Fuse = nullptr;
  std::string MountPoint;
  time_t Started = 0;
};
static CShared &g = *new CShared;

typedef std::unique_lock<std::mutex> CLock;

// this program's own requests come from the main thread, which extracts:
// they must not wait for it
static bool IsOwnRequest()
{
  return fuse_get_context()->pid == getpid();
}

static void Touch(CDrag &d)
{
  d.LastUse = CClock::now();
  if (!IsOwnRequest())
  {
    d.Used = true;
    g.Used = true;
    g.LastUse = d.LastUse;
  }
}

static void Wait(CLock &lock)
{
  g.Changed.wait_for(lock, std::chrono::milliseconds(100));
}

bool LeadsOut(const std::string &path, const std::string &link)
{
  if (link.empty() || link[0] == '/')
    return true;
  int depth = (int)std::count(path.begin(), path.end(), '/');
  size_t pos = 0;
  while (pos <= link.size())
  {
    const size_t end = std::min(link.find('/', pos), link.size());
    const std::string part = link.substr(pos, end - pos);
    if (part == "..")
    {
      if (--depth < 0)
        return true;
    }
    else if (!part.empty() && part != ".")
      depth++;
    pos = end + 1;
  }
  return false;
}

static void SetTree(CDrag &d, const std::vector<Item> &items)
{
  d.Items = items;
  d.Children.assign(items.size(), std::vector<int>());
  d.Top.clear();
  d.Paths.clear();
  for (size_t i = 0; i < items.size(); i++)
  {
    const std::string &path = items[i].path;
    d.Paths[path] = (int)i;
    const size_t slash = path.rfind('/');
    const auto parent = slash == std::string::npos ? d.Paths.end() : d.Paths.find(path.substr(0, slash));
    (parent == d.Paths.end() ? d.Top : d.Children[(size_t)parent->second]).push_back((int)i);
  }
  // a folder is where its first file is
  std::vector<unsigned> order(items.size());
  for (size_t i = items.size(); i-- != 0;)
  {
    order[i] = items[i].order;
    for (const int c : d.Children[i])
      order[i] = std::min(order[i], order[(size_t)c]);
  }
  const auto isBefore = [&order](int a, int b) { return order[(size_t)a] < order[(size_t)b]; };
  std::stable_sort(d.Top.begin(), d.Top.end(), isBefore);
  for (std::vector<int> &c : d.Children)
    std::stable_sort(c.begin(), c.end(), isBefore);
}

// ---------- the content of files (with the lock held) ----------

static void DropData(CFile &f);

// no longer in memory
static void Unkeep(CDrag &d, int index, const CFile &f)
{
  const auto it = std::find(d.Kept.begin(), d.Kept.end(), index);
  if (it == d.Kept.end())
    return;
  d.Kept.erase(it);
  d.KeptSize -= f.End;
}

static void DropData(CFile &f)
{
  f.Chunks.clear();
  f.Temp.reset();
  f.Base = f.End;
}

static bool HasStart(const CFile &f)
{
  return f.Base == 0 && (f.End == 0 || f.Temp || !f.Chunks.empty());
}

static bool WriteFd(int fd, const char *data, size_t size, UInt64 offset)
{
  while (size != 0)
  {
    const ssize_t n = pwrite(fd, data, size, (off_t)offset);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false;
    data += n;
    size -= (size_t)n;
    offset += (UInt64)n;
  }
  return true;
}

// moves the content to a temp file, where the rest follows
static bool Spill(const CDrag &d, CFile &f)
{
  // it has no name, and goes with its handle
  int fd = open(d.Files.c_str(), O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
  if (fd < 0)
  {
    std::string name = d.Files + "/XXXXXX";
    fd = mkostemp(&name[0], O_CLOEXEC);
    if (fd < 0)
      return false;
    unlink(name.c_str());
  }
  const auto temp = std::make_shared<CTemp>(fd);
  UInt64 offset = 0;
  for (const std::vector<char> &c : f.Chunks)
  {
    if (!WriteFd(fd, c.data(), c.size(), offset))
      return false;
    offset += c.size();
  }
  g.Spilled += offset;
  f.Temp = temp;
  f.TempBase = f.Base;
  f.Chunks.clear();
  f.Chunks.shrink_to_fit();
  return true;
}

// a file that is extracted and that nothing has open: what of it stays?
static void Trim(CDrag &d, int index, CFile &f)
{
  if ((f.State != CFile::kDone && f.State != CFile::kFailed) || f.NumReaders != 0)
    return;
  const bool isFailed = f.State == CFile::kFailed;
  const bool wasRead = isFailed ? f.MaxRead != 0 : f.MaxRead >= f.End;
  if (wasRead && !f.WasRead)
  {
    f.WasRead = true;
    d.NumUnread--;
  }
  if (isFailed)
    return;
  if (f.Temp)
  {
    if (wasRead)
      DropData(f);
    return;
  }
  if (!HasStart(f) || f.End == 0)
  {
    DropData(f);
    return;
  }
  if (f.End > kSmall && wasRead)
  {
    Unkeep(d, index, f);
    DropData(f);
    return;
  }
  // Others stay, as long as there aren't too many: those that weren't read
  // yet, and small ones, as programs often read the start of a file to tell
  // its type, and then open it again to copy it.
  if (std::find(d.Kept.begin(), d.Kept.end(), index) != d.Kept.end())
    return;
  d.Kept.push_back(index);
  d.KeptSize += f.End;
  for (size_t i = 0; d.KeptSize > kKeep && i < d.Kept.size();)
  {
    CFile &k = d.Contents[d.Kept[i]];
    if (k.NumReaders != 0)
    {
      i++;
      continue;
    }
    d.KeptSize -= k.End;
    if (k.MaxRead >= k.End || !Spill(d, k))
      DropData(k);
    d.Kept.erase(d.Kept.begin() + (ptrdiff_t)i);
  }
}

static void NeedJob(int id, CDrag &d)
{
  if (d.HasJob || d.Failed || g.Closing)
    return;
  d.HasJob = true;
  const std::function<void(int)> serve = d.Serve;
  QMetaObject::invokeMethod(qApp, [serve, id]() { serve(id); }, Qt::QueuedConnection);
}

static void Want(int id, CDrag &d, int index)
{
  if (std::find(d.Wanted.begin(), d.Wanted.end(), index) == d.Wanted.end())
    d.Wanted.push_back(index);
  NeedJob(id, d);
  g.Changed.notify_all();
}

// what was read before is gone: the file has to be extracted once more
static void StartOver(int id, CDrag &d, int index, CFile &f)
{
  Unkeep(d, index, f);
  DropData(f);
  f.State = CFile::kPending;
  f.Base = f.End = f.MaxRead = 0;
  f.ToTemp = true;
  f.Skip = false;
  Want(id, d, index);
}

// ---------- the extraction's side ----------

static std::shared_ptr<CDrag> GetDrag(int id)
{
  const auto it = g.Drags.find(id);
  return it == g.Drags.end() ? std::shared_ptr<CDrag>() : it->second;
}

int Feed::NextWanted()
{
  CLock lock(g.Mutex);
  const std::shared_ptr<CDrag> d = GetDrag(_id);
  if (!d)
    return -1;
  for (;;)
  {
    lock.unlock();
    const bool stop = _stop();
    lock.lock();
    if (stop || g.Closing)
      return -1;
    while (!d->Wanted.empty())
    {
      const int index = d->Wanted.front();
      d->Wanted.pop_front();
      const CFile &f = d->Contents[index];
      if (f.State == CFile::kPending && f.NumReaders != 0)
        return index;
    }
    if (d->NumUnread == 0 || CClock::now() - d->LastUse > kIdleTime)
    {
      d->HasJob = false;
      return -1;
    }
    Wait(lock);
  }
}

int Feed::Find(const std::string &path)
{
  CLock lock(g.Mutex);
  const std::shared_ptr<CDrag> d = GetDrag(_id);
  if (!d)
    return -1;
  const auto it = d->Paths.find(path);
  if (it == d->Paths.end() || d->Items[(size_t)it->second].isDir || !d->Items[(size_t)it->second].link.empty())
    return -1;
  return d->Contents[it->second].State == CFile::kPending ? it->second : -1;
}

void Feed::Begin(int item)
{
  CLock lock(g.Mutex);
  _item = -1;
  const std::shared_ptr<CDrag> d = GetDrag(_id);
  if (!d)
    return;
  CFile &f = d->Contents[item];
  if (f.State != CFile::kPending)
    return;
  f.State = CFile::kProducing;
  _item = item;
}

bool Feed::Write(const void *data2, size_t size)
{
  const char *data = (const char *)data2;
  CLock lock(g.Mutex);
  const std::shared_ptr<CDrag> d = GetDrag(_id);
  if (!d || _item < 0)
    return false;
  CFile &f = d->Contents[_item];
  CClock::time_point full = CClock::time_point::max();
  while (size != 0)
  {
    if (g.Closing)
      return false;
    if (f.Skip)
    {
      f.Chunks.clear();
      f.End += size;
      return true;
    }
    if (f.ToTemp && !f.Temp && !Spill(*d, f))
      return false;
    if (f.Temp)
    {
      // only this thread writes, and what is behind End isn't read
      const std::shared_ptr<CTemp> temp = f.Temp;
      const UInt64 offset = f.End - f.TempBase;
      lock.unlock();
      const bool ok = WriteFd(temp->Fd, data, size, offset);
      lock.lock();
      f.End += size;
      g.Spilled += size;
      g.Changed.notify_all();
      return ok && !_stop();
    }
    if (f.End < f.MaxRead + kAhead)
    {
      if (f.Chunks.empty() || f.Chunks.back().size() == kChunk)
      {
        while (!f.Chunks.empty() && f.Base + kChunk + kBehind <= f.MaxRead)
        {
          f.Chunks.pop_front();
          f.Base += kChunk;
        }
        f.Chunks.emplace_back();
        f.Chunks.back().reserve(kChunk);
      }
      std::vector<char> &c = f.Chunks.back();
      const size_t n = std::min(size, kChunk - c.size());
      c.insert(c.end(), data, data + n);
      data += n;
      size -= n;
      f.End += n;
      g.Changed.notify_all();
      continue;
    }
    // No room until it is read on. But a program that waits for another file
    // won't do that; nor is it known whether a file will be read at all.
    const CClock::time_point now = CClock::now();
    if (full == CClock::time_point::max())
      full = now;
    bool othersWait = false;
    for (const auto &c : d->Contents)
      if (c.first != _item && c.second.NumWaiting != 0)
        othersWait = true;
    if (f.NumReaders == 0 && !othersWait && now - d->LastUse > kAbandonTime)
    {
      f.Chunks.clear();
      f.Base = f.End = f.MaxRead = 0;
      f.State = CFile::kPending;
      _item = -1;
      _wasAbandoned = true;
      return false;
    }
    if (othersWait && (f.NumReaders == 0 || now - full > std::chrono::seconds(1)))
    {
      if (!Spill(*d, f))
        return false;
      continue;
    }
    Wait(lock);
    lock.unlock();
    const bool stop = _stop();
    lock.lock();
    if (stop)
      return false;
  }
  return true;
}

void Feed::End(bool ok)
{
  CLock lock(g.Mutex);
  const std::shared_ptr<CDrag> d = GetDrag(_id);
  if (!d || _item < 0)
    return;
  CFile &f = d->Contents[_item];
  f.State = ok ? CFile::kDone : CFile::kFailed;
  if (f.Skip && ok)
    StartOver(_id, *d, _item, f);
  else
  {
    if (!f.Chunks.empty())
      f.Chunks.back().shrink_to_fit();
    Trim(*d, _item, f);
  }
  _item = -1;
  g.Changed.notify_all();
}

void SetItems(int id, const std::vector<Item> &items)
{
  CLock lock(g.Mutex);
  if (const std::shared_ptr<CDrag> d = GetDrag(id))
  {
    SetTree(*d, items);
    d->AllItems = true;
    for (const Item &i : items)
      if (!i.isDir && (!i.isLink || i.link.empty()))
        d->NumUnread++;
    g.Changed.notify_all();
  }
}

bool HasItems(int id)
{
  CLock lock(g.Mutex);
  const std::shared_ptr<CDrag> d = GetDrag(id);
  return d && d->AllItems;
}

static size_t CountFiles(const std::string &dir)
{
  size_t num = 0;
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    if (it->symlink_status(ec).type() == std::filesystem::file_type::regular)
      num++;
  return num;
}

void SetFiles(int id, bool ok)
{
  CLock lock(g.Mutex);
  if (const std::shared_ptr<CDrag> d = GetDrag(id))
  {
    (ok ? d->InFiles : d->Failed) = true;
    if (ok)
      d->NumUnread = CountFiles(d->Files);
    d->HasJob = false;
    d->LastUse = g.LastUse = CClock::now();
    g.Changed.notify_all();
  }
}

void JobEnded(int id, bool ok)
{
  CLock lock(g.Mutex);
  const std::shared_ptr<CDrag> d = GetDrag(id);
  if (!d)
    return;
  d->HasJob = false;
  for (auto &c : d->Contents)
    if (c.second.State == CFile::kProducing)
      c.second.State = CFile::kFailed;
  if (!ok)
    d->Failed = true;
  else if (!d->Wanted.empty())
    NeedJob(id, *d);    // since its last look
  g.Changed.notify_all();
}

// ---------- the file system ----------

struct CPath
{
  std::shared_ptr<CDrag> Drag;
  int Id = 0;
  int Index = -1;         // of the item, -1: the drag's own folder
  std::string Path;       // in the drag's folder
  std::string Real() const { return Drag->Files + '/' + Path; }
  const Item &Get() const { return Drag->Items[(size_t)Index]; }
};

// waits until the items inside dragged folders are known, and for the
// extraction if it has to be done first
static int WaitForItems(CLock &lock, const CPath &p)
{
  CDrag &d = *p.Drag;
  while (!d.AllItems && !d.InFiles)
  {
    if (IsOwnRequest())
      return -EAGAIN;
    if (d.Failed || g.Closing)
      return -EIO;
    NeedJob(p.Id, d);
    if (fuse_interrupted())
      return -EINTR;
    Wait(lock);
    Touch(d);
  }
  return 0;
}

// "/<id>[/<path>]"
static int Parse(CLock &lock, const char *path, CPath &p)
{
  char *end;
  const long id = strtol(path + 1, &end, 10);
  if (end == path + 1 || (*end != 0 && *end != '/'))
    return -ENOENT;
  p.Id = (int)id;
  p.Drag = GetDrag(p.Id);
  if (!p.Drag)
    return -ENOENT;
  Touch(*p.Drag);
  if (*end == 0 || end[1] == 0)
    return 0;
  p.Path = end + 1;
  if (p.Path.find('/') != std::string::npos)
    if (const int res = WaitForItems(lock, p))
      return res;
  if (p.Drag->InFiles)
    return 0;
  const auto it = p.Drag->Paths.find(p.Path);
  if (it == p.Drag->Paths.end())
    return -ENOENT;
  p.Index = it->second;
  return 0;
}

// a part of a file's content, once it's extracted
static int ReadContent(CLock &lock, const CPath &p, char *buf, size_t size, UInt64 offset)
{
  CDrag &d = *p.Drag;
  CFile &f = d.Contents[p.Index];
  Touch(d);
  f.MaxRead = std::max(f.MaxRead, offset + size);
  g.Changed.notify_all();
  for (;;)
  {
    const bool isEnd = f.State == CFile::kDone || f.State == CFile::kFailed;
    if (offset < f.Base)
    {
      if (f.State == CFile::kFailed)
        return -EIO;
      if (isEnd)
        StartOver(p.Id, d, p.Index, f);
      else
        f.Skip = true;
    }
    else if (!f.Skip && offset < f.End && (isEnd || offset + size <= f.End))
    {
      size = (size_t)std::min((UInt64)size, f.End - offset);
      if (f.Temp)
      {
        const std::shared_ptr<CTemp> temp = f.Temp;
        const off_t pos = (off_t)(offset - f.TempBase);
        lock.unlock();
        const ssize_t n = pread(temp->Fd, buf, size, pos);
        lock.lock();
        return n < 0 ? -EIO : (int)n;
      }
      size_t done = 0;
      while (done != size)
      {
        const UInt64 pos = offset + done - f.Base;
        const std::vector<char> &c = f.Chunks[(size_t)(pos / kChunk)];
        const size_t start = (size_t)(pos % kChunk);
        const size_t n = std::min(size - done, c.size() - start);
        memcpy(buf + done, c.data() + start, n);
        done += n;
      }
      return (int)size;
    }
    else if (isEnd)
      return f.State == CFile::kDone ? 0 : -EIO;
    if (d.Failed || g.Closing)
      return -EIO;
    if (f.State == CFile::kPending)
      Want(p.Id, d, p.Index);
    if (fuse_interrupted())
      return -EINTR;
    f.NumWaiting++;
    Wait(lock);
    f.NumWaiting--;
    Touch(d);
  }
}

static int Op_GetAttr(const char *path, struct stat *st, fuse_file_info *)
{
  memset(st, 0, sizeof(*st));
  st->st_uid = getuid();
  st->st_gid = getgid();
  st->st_nlink = 1;
  st->st_mtime = st->st_ctime = st->st_atime = g.Started;
  st->st_mode = S_IFDIR | 0700;
  if (path[1] == 0)
    return 0;
  CLock lock(g.Mutex);
  CPath p;
  if (const int res = Parse(lock, path, p))
    return res;
  if (p.Path.empty())
    return 0;
  if (p.Drag->InFiles)
    return lstat(p.Real().c_str(), st) == 0 ? 0 : -errno;
  const Item &item = p.Get();
  const mode_t mode = item.mode != 0 ? item.mode : (item.isDir ? 0755 : 0644);
  if (item.isDir)
    st->st_mode = S_IFDIR | mode;
  else if (item.isLink)
  {
    st->st_mode = S_IFLNK | 0777;
    st->st_size = (off_t)(item.link.empty() ? item.size : item.link.size());
  }
  else
  {
    st->st_mode = S_IFREG | mode;
    st->st_size = (off_t)item.size;
    const auto c = p.Drag->Contents.find(p.Index);
    if (c != p.Drag->Contents.end() && c->second.State == CFile::kDone)
      st->st_size = (off_t)c->second.End;
    st->st_blocks = (blkcnt_t)((st->st_size + 511) / 512);
  }
  if (item.mtime != 0)
  {
    st->st_mtim.tv_sec = (time_t)item.mtime;
    st->st_mtim.tv_nsec = item.mtimeNs;
  }
  return 0;
}

static int Op_ReadLink(const char *path, char *buf, size_t size)
{
  CLock lock(g.Mutex);
  CPath p;
  if (const int res = Parse(lock, path, p))
    return res;
  if (p.Path.empty() || size == 0)
    return -EINVAL;
  if (p.Drag->InFiles)
  {
    const ssize_t n = readlink(p.Real().c_str(), buf, size - 1);
    if (n < 0)
      return -errno;
    buf[n] = 0;
    return 0;
  }
  if (!p.Drag->AllItems)
  {
    if (const int res = WaitForItems(lock, p))
      return res;
    // now they may be in a folder, and have other indices
    lock.unlock();
    return Op_ReadLink(path, buf, size);
  }
  if (!p.Get().isLink)
    return -EINVAL;
  std::string link = p.Get().link;
  if (link.empty())
  {
    if (IsOwnRequest())
      return -EAGAIN;
    char target[4096];
    CFile &f = p.Drag->Contents[p.Index];
    f.NumReaders++;
    const int n = ReadContent(lock, p, target, sizeof(target), 0);
    f.NumReaders--;
    Trim(*p.Drag, p.Index, f);
    if (n <= 0)
      return n == 0 ? -EIO : n;
    link.assign(target, (size_t)n);
    if (LeadsOut(p.Path, link))
      return -EPERM;
  }
  strncpy(buf, link.c_str(), size - 1);
  buf[size - 1] = 0;
  return 0;
}

static int Op_ReadDir(const char *path, void *buf, fuse_fill_dir_t fill, off_t,
    fuse_file_info *, fuse_readdir_flags)
{
  const fuse_fill_dir_flags none = (fuse_fill_dir_flags)0;
  fill(buf, ".", nullptr, 0, none);
  fill(buf, "..", nullptr, 0, none);
  if (path[1] == 0)
    return 0;
  CLock lock(g.Mutex);
  CPath p;
  if (const int res = Parse(lock, path, p))
    return res;
  if (!p.Path.empty())
    if (const int res = WaitForItems(lock, p))
      return res;
  if (p.Drag->InFiles && !p.Path.empty())
  {
    DIR *dir = opendir(p.Real().c_str());
    if (!dir)
      return -errno;
    while (const dirent *e = readdir(dir))
      if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
        fill(buf, e->d_name, nullptr, 0, none);
    closedir(dir);
    return 0;
  }
  // the items may have been listed anew while this waited
  if (!p.Path.empty())
  {
    const auto it = p.Drag->Paths.find(p.Path);
    if (it == p.Drag->Paths.end())
      return -ENOENT;
    p.Index = it->second;
  }
  for (const int i : p.Path.empty() ? p.Drag->Top : p.Drag->Children[(size_t)p.Index])
  {
    const std::string &name = p.Drag->Items[(size_t)i].path;
    fill(buf, name.c_str() + (p.Path.empty() ? 0 : p.Path.size() + 1), nullptr, 0, none);
  }
  return 0;
}

struct CHandle
{
  CPath Path;
  int Fd = -1;      // of an extracted file
};

static int Op_Open(const char *path, fuse_file_info *fi)
{
  if ((fi->flags & O_ACCMODE) != O_RDONLY)
    return -EROFS;
  CLock lock(g.Mutex);
  auto h = std::make_unique<CHandle>();
  CPath &p = h->Path;
  if (const int res = Parse(lock, path, p))
    return res;
  if (p.Path.empty())
    return -EISDIR;
  if (const int res = WaitForItems(lock, p))
    return res;
  if (p.Drag->InFiles)
  {
    h->Fd = open(p.Real().c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (h->Fd < 0)
      return -errno;
  }
  else
  {
    const auto it = p.Drag->Paths.find(p.Path);
    if (it == p.Drag->Paths.end())
      return -ENOENT;
    p.Index = it->second;
    if (p.Get().isDir || p.Get().isLink)
      return p.Get().isDir ? -EISDIR : -ELOOP;
    CFile &f = p.Drag->Contents[p.Index];
    f.NumReaders++;
    // the archive may have empty files at its end
    if (f.State == CFile::kPending && p.Get().sizeKnown && p.Get().size == 0)
      f.State = CFile::kDone;
    if (f.State == CFile::kPending)
      Want(p.Id, *p.Drag, p.Index);
    g.Changed.notify_all();
  }
  // the size may be unknown or wrong: read to the end, whatever the kernel
  // thinks that is
  fi->direct_io = 1;
  if (!IsOwnRequest())
    p.Drag->IsCopied = true;
  fi->fh = (uint64_t)(uintptr_t)h.release();
  g.NumOpen++;
  return 0;
}

static int Op_Read(const char *, char *buf, size_t size, off_t offset, fuse_file_info *fi)
{
  CHandle &h = *(CHandle *)(uintptr_t)fi->fh;
  if (h.Fd >= 0)
  {
    const ssize_t n = pread(h.Fd, buf, size, offset);
    return n < 0 ? -errno : (int)n;
  }
  CLock lock(g.Mutex);
  return ReadContent(lock, h.Path, buf, size, (UInt64)offset);
}

static int Op_Release(const char *, fuse_file_info *fi)
{
  const std::unique_ptr<CHandle> h((CHandle *)(uintptr_t)fi->fh);
  CLock lock(g.Mutex);
  if (h->Fd >= 0)
  {
    close(h->Fd);
    CDrag &d = *h->Path.Drag;
    if (d.ReadFiles.insert(h->Path.Path).second && d.NumUnread != 0)
      d.NumUnread--;
  }
  else
  {
    CFile &f = h->Path.Drag->Contents[h->Path.Index];
    f.NumReaders--;
    Trim(*h->Path.Drag, h->Path.Index, f);
  }
  g.NumOpen--;
  h->Path.Drag->LastUse = g.LastUse = CClock::now();
  g.Changed.notify_all();
  return 0;
}

// ---------- the mount ----------

static void Unmount(const std::string &dir)
{
  // lazily: a program may still have something in it open
  const char *const args[] = { "fusermount3", "-u", "-q", "-z", "--", dir.c_str(), nullptr };
  pid_t pid;
  if (posix_spawnp(&pid, args[0], nullptr, nullptr, const_cast<char *const *>(args), environ) == 0)
  {
    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  }
  rmdir(dir.c_str());
}

static const char * const kPrefix = "7zfm-qt.";

// Left by an instance that crashed or was killed: the folder, which
// auto_unmount doesn't remove, or a mount nobody answers for, if fusermount3
// was killed too.
static void RemoveStale(const QString &base)
{
  struct stat baseStat;
  if (stat(QFile::encodeName(base).constData(), &baseStat) != 0)
    return;
  DIR *dir = opendir(QFile::encodeName(base).constData());
  if (!dir)
    return;
  while (const dirent *e = readdir(dir))
  {
    if (strncmp(e->d_name, kPrefix, strlen(kPrefix)) != 0)
      continue;
    const std::string path = QFile::encodeName(base).toStdString() + '/' + e->d_name;
    struct stat st;
    if (stat(path.c_str(), &st) != 0)
    {
      if (errno == ENOTCONN)
        Unmount(path);
    }
    // not mounted, and not about to be by another instance
    else if (st.st_dev == baseStat.st_dev && time(nullptr) - st.st_mtime > 60)
      rmdir(path.c_str());
  }
  closedir(dir);
}

static std::set<int> OpenFiles()
{
  std::set<int> fds;
  if (DIR *dir = opendir("/proc/self/fd"))
  {
    while (const dirent *e = readdir(dir))
      if (e->d_name[0] != '.' && atoi(e->d_name) != dirfd(dir))
        fds.insert(atoi(e->d_name));
    closedir(dir);
  }
  return fds;
}

static bool Mount()
{
  if (g.Fuse)
    return true;
  QString base = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
  if (base.isEmpty())
    base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
  if (base.isEmpty() || !QDir().mkpath(base))
    return false;
  RemoveStale(base);
  std::string dir = QFile::encodeName(base).toStdString() + '/' + kPrefix + "XXXXXX";
  if (!mkdtemp(&dir[0]))
    return false;

  static fuse_operations ops;
  ops.getattr = Op_GetAttr;
  ops.readlink = Op_ReadLink;
  ops.readdir = Op_ReadDir;
  ops.open = Op_Open;
  ops.read = Op_Read;
  ops.release = Op_Release;
  // no caching: sizes and times change when the files are extracted
  // auto_unmount: fusermount3 stays, and unmounts it if this program is killed
  const char *const args[] = { "7zfm-qt", "-o",
      "ro,nosuid,nodev,auto_unmount,fsname=7zfm-qt,subtype=7zfm-qt,attr_timeout=0,entry_timeout=0,negative_timeout=0" };
  fuse_args fa = FUSE_ARGS_INIT(3, const_cast<char **>(args));
  fuse *f = fuse_new(&fa, &ops, sizeof(ops), nullptr);
  fuse_opt_free_args(&fa);
  if (!f)
  {
    rmdir(dir.c_str());
    return false;
  }
  const std::set<int> before = OpenFiles();
  if (fuse_mount(f, dir.c_str()) != 0)
  {
    fuse_destroy(f);
    rmdir(dir.c_str());
    return false;
  }
  // fusermount3 waits for the end of a socket that libfuse leaves open here.
  // Programs that we start (a viewer) must not keep it.
  for (const int fd : OpenFiles())
    if (before.count(fd) == 0)
      fcntl(fd, F_SETFD, FD_CLOEXEC);
  g.Fuse = f;
  g.MountPoint = dir;
  g.Started = time(nullptr);
  std::thread([f]() {
    // signals are for the main thread
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, nullptr);
    fuse_loop_config *config = fuse_loop_cfg_create();
    // each open that waits for the extraction holds one
    fuse_loop_cfg_set_max_threads(config, 100);
    fuse_loop_mt(f, config);
    fuse_loop_cfg_destroy(config);
  }).detach();
  return true;
}

QString Add(const std::vector<Item> &items, const QString &files,
    const std::function<void(int id)> &serve, int &id)
{
  if (!Mount())
  {
    qWarning("7zfm-qt: can't mount a FUSE folder (is fuse3 installed?): files can only be dragged to Dolphin");
    return QString();
  }
  auto drag = std::make_shared<CDrag>();
  SetTree(*drag, items);
  drag->Files = QFile::encodeName(files).toStdString();
  drag->Serve = serve;
  CLock lock(g.Mutex);
  id = ++g.LastId;
  g.Drags[id] = drag;
  return QFile::decodeName(g.MountPoint.c_str()) + QLatin1Char('/') + QString::number(id);
}

void SetCopied(int id)
{
  CLock lock(g.Mutex);
  if (const std::shared_ptr<CDrag> d = GetDrag(id))
    d->IsCopied = true;
}

void SetDirect(int id)
{
  CLock lock(g.Mutex);
  if (const std::shared_ptr<CDrag> d = GetDrag(id))
    d->Direct = true;
}

// whether a program has yet to read some of the files
static bool IsUnfinished(const CDrag &d)
{
  return d.IsCopied && d.Used && !d.Direct && !d.Failed
      && (d.NumUnread != 0 || (!d.AllItems && !d.InFiles));
}

static bool IsCopying(const CDrag &d)
{
  return (d.HasJob && d.IsCopied && !d.Direct)
      || (IsUnfinished(d) && CClock::now() - d.LastUse < kPauseTime);
}

bool IsCopying(int id)
{
  CLock lock(g.Mutex);
  const std::shared_ptr<CDrag> d = GetDrag(id);
  return d && IsCopying(*d);
}

bool IsCopying()
{
  CLock lock(g.Mutex);
  if (g.Closing)
    return false;
  if (g.NumOpen != 0)
    return true;
  for (const auto &d : g.Drags)
    if (IsCopying(*d.second))
      return true;
  return false;
}

bool WasJustUsed()
{
  CLock lock(g.Mutex);
  return !g.Closing && g.Used && CClock::now() - g.LastUse < std::chrono::seconds(2);
}

void Stop()
{
  CLock lock(g.Mutex);
  g.Closing = true;
  g.Changed.notify_all();
}

UInt64 SpilledBytes()
{
  CLock lock(g.Mutex);
  return g.Spilled;
}

void Unmount()
{
  if (!g.Fuse)
    return;
  {
    CLock lock(g.Mutex);
    g.Closing = true;
    // they hold the temp folders
    for (const auto &d : g.Drags)
      d.second->Serve = nullptr;
    g.Changed.notify_all();
  }
  Unmount(g.MountPoint);
  g.Fuse = nullptr;
}

}
