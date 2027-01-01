// ShellCommand.cpp -- the commands of upstream's Explorer context menu
// (Explorer/ContextMenu.cpp: CZipContextMenu::QueryContextMenu builds each
// command's folder and archive name, InvokeCommandCommon runs it), for the
// file managers' menu entries. Upstream's menu starts 7zG.exe for these;
// here they run in this process, with only their own dialogs on screen.

#include "Common/MyException.h"
#include "Common/StringConvert.h"

#include "Windows/FileDir.h"
#include "Windows/FileFind.h"

#include "7zip/UI/Common/ArchiveName.h"
#include "7zip/UI/Common/EnumDirItems.h"
#include "7zip/UI/Common/ZipRegistry.h"
#include "7zip/UI/FileManager/LangUtils.h"
#include "7zip/UI/FileManager/resource.h"

#include "CompressCall.h"
#include "HashGUI.h"
#include "Messages.h"
#include "QtConv.h"
#include "ShellCommand.h"
#include "UiLang.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryFile>

#include <cstdio>

UString GetSubFolderNameForExtract(const UString &arcName);  // PanelCopy.cpp

static const char * const kCommands[] =
{
  "--extract", "--extract-here", "--extract-to", "--test",
  "--add", "--add-7z", "--add-zip", "--hash", "--hash-file", "--hash-test",
  "--add-email", "--add-7z-email", "--add-zip-email",
  "--run-add", "--run-extract"
};

// what comes before the files
static int NumParams(const QString &cmd)
{
  return cmd == QLatin1String("--run-add") ? 2
      : cmd == QLatin1String("--hash") || cmd == QLatin1String("--run-extract") ? 1 : 0;
}

bool IsShellCommand(const QString &arg)
{
  for (const char *c : kCommands)
    if (arg == QLatin1String(c))
      return true;
  return false;
}

QString AbsoluteArgPath(const QString &arg)
{
  if (arg.isEmpty())
    return arg;  // not the current folder
  // not QFileInfo for a relative one: the current folder's name may not be
  // UTF-8 either
  FString dir;
  if (arg.startsWith(QLatin1Char('/')) || !NWindows::NFile::NDir::GetCurrentDir(dir))
    return QFileInfo(arg).absoluteFilePath();
  return QDir::cleanPath(ToQ(fs2us(dir)) + QLatin1Char('/') + arg);
}

static void ShowError(const UString &message)
{
  if (g_UiHooks)
    g_UiHooks->ShowError(message);
}

// upstream CalcChecksum (UI/Common/CompressCall2.cpp), without the
// (arcFileName) case: --hash-file goes through CompressFiles() as there
static void CalcChecksum(const UStringVector &paths, const UString &methodName)
{
  try
  {
    NWildcard::CCensor censor;
    FOR_VECTOR (i, paths)
      censor.AddPreItem_NoWildcard(paths[i]);
    censor.AddPathsToCensor(NWildcard::k_RelatPath);
    CHashOptions options;
    options.Methods.Add(methodName);
    bool messageWasDisplayed = false;
    const HRESULT res = HashCalcGUI(EXTERNAL_CODECS_VARS_G censor, options, messageWasDisplayed);
    if (res != S_OK && res != E_ABORT && !messageWasDisplayed)
      ShowError(HResultToMessage(res));
  }
  catch (const CSystemException &e) { ShowError(HResultToMessage(e.ErrorCode)); }
  catch (const UString &s) { ShowError(s); }
  catch (...) { ShowError(UString("Error")); }
}

bool RunShellCommand(const QStringList &args, int &exitCode)
{
  if (args.isEmpty() || !IsShellCommand(args[0]))
    return false;
  const QString cmd = args[0];
  exitCode = 2;

  const int first = 1 + NumParams(cmd);
  if (cmd == QLatin1String("--hash") && args.size() < 2)
  {
    fprintf(stderr, "7zfm-qt: --hash needs a method\n");
    return true;
  }
  if (args.size() <= first)
  {
    fprintf(stderr, "7zfm-qt: %s needs files\n", qPrintable(cmd));
    return true;
  }

  // file managers pass absolute paths; keep symbolic links as they are
  UStringVector params, paths;
  for (int i = 1; i < first; i++)
    params.Add(ToU(args[i]));
  for (int i = first; i < args.size(); i++)
    paths.Add(ToU(AbsoluteArgPath(args[i])));
  exitCode = RunShellCommand(cmd, params, paths);
  return true;
}

int RunShellCommand(const QString &cmd, const UStringVector &params, const UStringVector &paths)
{
  NWindows::NFile::NFind::CFileInfo fi0;
  bool haveDirs = false;
  FOR_VECTOR (i, paths)
  {
    NWindows::NFile::NFind::CFileInfo fi;
    if (!fi.Find(us2fs(paths[i])))
    {
      ShowError(LangString(IDS_Z7QT_CANNOT_FIND_FILE) + L" " + paths[i]);
      return 2;
    }
    if (i == 0)
      fi0 = fi;
    if (NWindows::NFile::NFind::DoesDirExist_FollowLink(us2fs(paths[i])))
      haveDirs = true;
  }
  UString folderPrefix = paths[0];
  folderPrefix.DeleteFrom((unsigned)(folderPrefix.ReverseFind_PathSepar() + 1));

  int exitCode = 0;

  if (cmd == QLatin1String("--extract") || cmd == QLatin1String("--extract-here")
      || cmd == QLatin1String("--extract-to"))
  {
    if (haveDirs)
    {
      ShowError(LangString(IDS_SELECT_FILES));
      return 2;
    }
    UString specFolder ('*');
    if (paths.Size() == 1)
      specFolder = GetSubFolderNameForExtract(fs2us(fi0.Name));
    specFolder.Add_PathSepar();
    CContextMenuInfo ci;
    ci.Load();
    const bool here = (cmd == QLatin1String("--extract-here"));
    const bool to = (cmd == QLatin1String("--extract-to"));
    ExtractArchives(paths, here ? folderPrefix : folderPrefix + specFolder,
        !here && !to,           // showDialog: only "Extract files..."
        to && ci.ElimDup.Val,   // elimDup
        ci.WriteZone);
  }
  else if (cmd == QLatin1String("--run-extract"))
    ExtractArchives(paths, params[0],
        true,   // showDialog
        false,  // elimDup
        (UInt32)(Int32)-1);
  else if (cmd == QLatin1String("--test"))
    TestArchives(paths);
  else if (cmd == QLatin1String("--hash-test"))
    TestArchives(paths, true);  // hashMode
  else if (cmd == QLatin1String("--run-add"))
  {
    if (CompressFiles(params[0], params[1], UString(),
        true,   // addExtension
        paths,
        false,  // email
        true,   // showDialog
        true) != S_OK)
      exitCode = 1;
  }
  else if (cmd.startsWith(QLatin1String("--add")))
  {
    const bool email = cmd.endsWith(QLatin1String("-email"));
    const QString type = email ? cmd.chopped(6) : cmd;
    UString arcName_base;
    UString arcName = CreateArchiveName(paths,
        false, // isHash
        paths.Size() == 1 ? &fi0 : NULL,
        arcName_base);
    UString arcType;
    if (type != QLatin1String("--add"))
    {
      arcType = (type == QLatin1String("--add-7z")) ? "7z" : "zip";
      arcName.Add_Dot();
      arcName += arcType;
    }
    const bool showDialog = arcType.IsEmpty();
    if (CompressFiles(folderPrefix, arcName, arcType,
        showDialog, // addExtension
        paths,
        email,
        showDialog,
        true) != S_OK)
      exitCode = 1;
  }
  else if (cmd == QLatin1String("--hash"))
    CalcChecksum(paths, params[0]);
  else if (cmd == QLatin1String("--hash-file"))
  {
    UString arcName_base;
    UString name = CreateArchiveName(paths,
        true, // isHash
        paths.Size() == 1 ? &fi0 : NULL,
        arcName_base);
    name += ".sha256";
    if (CompressFiles(folderPrefix, name, UString("hash"),
        false, // addExtension
        paths,
        false, // email
        false, // showDialog
        true) != S_OK)
      exitCode = 1;
  }
  return exitCode;
}

// ---------- from the program's window ----------

bool g_StartProcesses = false;

static bool StartProcess(const QStringList &args, const UStringVector &names)
{
  if (!g_StartProcesses)
    return false;
  // the names go through a file that's gone from the disk once the other
  // process has it open
  QTemporaryFile file;
  if (!file.open())
    return false;
  FOR_VECTOR (i, names)
  {
    const FString name = us2fs(names[i]);
    const qint64 size = (qint64)name.Len() + 1;
    if (file.write(name.Ptr(), size) != size)
      return false;
  }
  if (!file.flush())
    return false;
  QProcess process;
  process.setProgram(QCoreApplication::applicationFilePath());
  // the tests' options for the other process, like --keys
  process.setArguments(qEnvironmentVariable("Z7QT_TEST_PROCESS").split(QLatin1Char(' '), Qt::SkipEmptyParts)
      + args + QStringList(QStringLiteral("--args-stdin")));
  process.setStandardInputFile(file.fileName());
  return process.startDetached();
}

void ReadArgsFromStdin(QStringList &args)
{
  if (args.isEmpty() || args.last() != QLatin1String("--args-stdin"))
    return;
  args.removeLast();
  QFile f;
  if (!f.open(stdin, QIODevice::ReadOnly))
    return;
  const QByteArray data = f.readAll();
  for (qsizetype pos = 0; pos < data.size();)
  {
    const qsizetype end = data.indexOf('\0', pos);
    if (end < 0)
      break;
    args << ToQ(fs2us(FString(data.constData() + pos)));
    pos = end + 1;
  }
}

void RunOperation(const QString &cmd, const UStringVector &params, const UStringVector &paths)
{
  UStringVector names = params;
  names += paths;
  if (!StartProcess(QStringList(cmd), names))
    RunShellCommand(cmd, params, paths);
}

void RunBenchmark(bool totalMode)
{
  QStringList args(QStringLiteral("b"));
  if (totalMode)
    args << QStringLiteral("-mm=*");
  if (!StartProcess(args, UStringVector()))
    Benchmark(totalMode);
}
