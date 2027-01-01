// SendEmail.cpp

#include "SendEmail.h"

#include "Common/IntToString.h"
#include "Windows/ErrorMsg.h"
#include "Windows/FileName.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <vector>

extern char **environ;

// The program that is started can be the e-mail program itself, which then
// runs on; an error comes within this time.
static const unsigned kWaitMs = 5000;

static bool ShowEmailError(const UString &message)
{
  MessageBoxW(NULL, UString("xdg-email: ") + message, L"7-Zip", MB_ICONERROR);
  return false;
}

bool SendByEmail(const CUpdateOptions &options)
{
  // as bytes: a name needn't be UTF-8
  std::vector<AString> args;
  args.emplace_back("xdg-email");
  args.emplace_back("--utf8");
  if (!options.EMailAddress.IsEmpty())
  {
    args.emplace_back("--to");
    args.push_back(us2fs(options.EMailAddress));
  }
  FOR_VECTOR (i, options.Commands)
  {
    FString path;
    if (!NWindows::NFile::NName::GetFullPath(us2fs(options.Commands[i].ArchivePath.GetFinalPath()), path))
      return ShowEmailError(NWindows::NError::MyFormatMessage(GetLastError_noZero_HRESULT()));
    args.emplace_back("--attach");
    args.push_back(path);
  }
  std::vector<char *> argv;
  for (AString &s : args)
    argv.push_back(s.Ptr_non_const());
  argv.push_back(NULL);

  posix_spawn_file_actions_t files;
  posix_spawn_file_actions_init(&files);
  for (int fd = 0; fd < 3; fd++)
    posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_RDWR, 0);
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);  // it can outlive this program
  pid_t pid;
  const int error = posix_spawnp(&pid, argv[0], &files, &attr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&files);
  posix_spawnattr_destroy(&attr);
  if (error != 0)
    return ShowEmailError(NWindows::NError::MyFormatMessage(HRESULT_FROM_WIN32((DWORD)error)));

  for (unsigned ms = 0; ms < kWaitMs; ms += 50)
  {
    int status;
    const pid_t res = waitpid(pid, &status, WNOHANG);
    if (res == pid && !(WIFEXITED(status) && WEXITSTATUS(status) == 0))
    {
      // (3: no program for it, 4: that one failed)
      UString s ("Error #");
      s.Add_UInt32(WIFEXITED(status) ? (UInt32)WEXITSTATUS(status) : 128 + (UInt32)WTERMSIG(status));
      return ShowEmailError(s);
    }
    if (res != 0)
      break;
    usleep(50 * 1000);
  }
  return true;
}
