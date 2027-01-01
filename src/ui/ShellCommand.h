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
//   --hash METHOD FILES...    CRC SHA: CRC32 CRC64 XXH64 MD5 SHA1 SHA256
//                             SHA384 SHA512 SHA3-256 BLAKE2sp, or * for all
//   --hash-file FILES...      CRC SHA > SHA-256 -> NAME.sha256
bool RunShellCommand(const QStringList &args, int &exitCode);

// One of these commands on full paths, for the items' context menu. They stay
// UString: 7-Zip has its own characters for the bytes of a name that isn't
// UTF-8, and QFile would take them for part of the name.
int RunShellCommand(const QString &cmd, const UString &method, const UStringVector &paths);

bool IsShellCommand(const QString &arg);

// the full path of a command-line argument
QString AbsoluteArgPath(const QString &arg);

#endif
