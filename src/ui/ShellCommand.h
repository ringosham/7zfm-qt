// ShellCommand.h -- the commands of upstream's Explorer context menu, run
// from the command line by the file managers' menu entries (data/menus) and
// by the items' context menu (ItemMenu.cpp).

#ifndef Z7QT_SHELL_COMMAND_H
#define Z7QT_SHELL_COMMAND_H

#include <QStringList>

#include "Common/MyString.h"

// (args) is the command line without the program name. If its first argument
// is one of the commands below, runs it on the files that follow and returns
// true with the exit status in (exitCode); otherwise returns false.
//
//   --extract FILES...        Extract files... (the extract dialog)
//   --extract-here FILES...   Extract Here
//   --extract-to FILES...     Extract to "NAME/" (to "*/" for several archives)
//   --test FILES...           Test archive
//   --add FILES...            Add to archive... (the compress dialog)
//   --add-7z FILES...         Add to "NAME.7z"
//   --add-zip FILES...        Add to "NAME.zip"
//   --add-email FILES...      Compress and email..., with the compress dialog
//   --add-7z-email FILES...   Compress to "NAME.7z" and email
//   --add-zip-email FILES...  Compress to "NAME.zip" and email
//   --hash METHOD FILES...    CRC SHA: CRC32 CRC64 XXH64 MD5 SHA1 SHA256
//                             SHA384 SHA512 SHA3-256 BLAKE2sp, or * for all
//   --hash-file FILES...      CRC SHA > SHA-256 -> NAME.sha256
//   --hash-test FILES...      CRC SHA > Test archive : Checksum (the files
//                             that a .sha256, .md5 or SHA256SUMS lists)
bool RunShellCommand(const QStringList &args, int &exitCode);

// One of these commands on full paths, for the items' context menu. They stay
// UString: 7-Zip has its own characters for the bytes of a name that isn't
// UTF-8, and QFile would take them for part of the name.
int RunShellCommand(const QString &cmd, const UStringVector &params, const UStringVector &paths);

// The same for the program's window: in a process of its own, as upstream's
// file manager starts 7zG, so that one can go on with other things. Here if
// that can't be started. There are two more commands for it:
//   --run-add FOLDER NAME FILES...    Add to archive..., with that folder and
//                                     name in the dialog
//   --run-extract FOLDER FILES...     Extract files..., with that folder
void RunOperation(const QString &cmd, const UStringVector &params, const UStringVector &paths);
void RunBenchmark(bool totalMode);

// whether RunOperation() starts processes; the tests look at this one's dialogs
extern bool g_StartProcesses;

// "--args-stdin" is for the arguments that standard input has, each with a
// zero byte after it: a command line can't have that many names
void ReadArgsFromStdin(QStringList &args);

bool IsShellCommand(const QString &arg);

// the full path of a command-line argument
QString AbsoluteArgPath(const QString &arg);

#endif
