// FreeSpace.cpp -- 7zfm-qt: see FreeSpace.h.

#include "FreeSpace.h"

#include "Common/MyCom.h"

#include <cstdlib>

#include <sys/stat.h>
#include <sys/statvfs.h>

// {9150CE57-7331-4A3A-972E-FC7CA786E4AA}
const GUID IID_IZ7QtFreeSpaceCallback =
  { 0x9150ce57, 0x7331, 0x4a3a, { 0x97, 0x2e, 0xfc, 0x7c, 0xa7, 0x86, 0xe4, 0xaa } };

static bool GetFreeSpace(const FString &path, UInt64 &free)
{
  const char *force = getenv("Z7QT_FREE_SPACE");
  if (force && *force)
  {
    free = strtoull(force, NULL, 10);
    return true;
  }
  // the file doesn't exist yet; its folder does (CreateFolders)
  FString dir = path.Left((unsigned)(path.ReverseFind_PathSepar() + 1));
  if (dir.IsEmpty())
    dir = ".";
  struct statvfs st;
  // no blocks at all: a file system that doesn't know its size
  if (statvfs(dir, &st) != 0 || st.f_blocks == 0)
    return false;
  free = (UInt64)st.f_bavail * (st.f_frsize ? st.f_frsize : st.f_bsize);
  return true;
}

HRESULT Z7Qt_CheckFreeSpace(IUnknown *callback, const FString &path, UInt64 size, bool replaces)
{
  UInt64 free = 0;
  if (!callback || !GetFreeSpace(path, free))
    return S_OK;
  if (size <= free)
    return S_OK;
  if (replaces)
  {
    struct stat st;
    // with other hard links to it, deleting this one frees nothing
    if (lstat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1)
      free += (UInt64)st.st_blocks * 512;
    if (size <= free)
      return S_OK;
  }
  CMyComPtr<IZ7QtFreeSpaceCallback> ask;
  callback->QueryInterface(IID_IZ7QtFreeSpaceCallback, (void **)&ask);
  return ask ? ask->AskFreeSpace(path, size, free) : S_OK;
}
