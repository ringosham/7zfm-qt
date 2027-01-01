// slow_opendir.c -- preloaded in run_gui.sh: folders below one named
// "slow-tree" take 20 ms each to open, so that there is time to stop a scan.

#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <string.h>
#include <unistd.h>

DIR *opendir(const char *path)
{
  static DIR *(*real)(const char *);
  if (!real)
    real = (DIR *(*)(const char *))dlsym(RTLD_NEXT, "opendir");
  if (strstr(path, "/slow-tree/"))
    usleep(20000);
  return real(path);
}
