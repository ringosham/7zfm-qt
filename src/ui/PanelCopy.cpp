// PanelCopy.cpp -- Panel::CopyTo (upstream FileManager/PanelCopy.cpp),
// Copy To / Move To (upstream CApp::OnCopy), Extract / Test
// (upstream CPanel::ExtractArchives / TestArchives).

#include "Panel.h"
#include "FolderModel.h"

#include "Common/IntToString.h"
#include "Common/StringConvert.h"
#include "Common/Wildcard.h"
#include "Windows/FileDir.h"
#include "Windows/FileFind.h"
#include "Windows/FileName.h"
#include "Windows/PropVariant.h"
#include "Windows/PropVariantConv.h"

#include "7zip/PropID.h"
#include "7zip/UI/Common/ExtractingFilePath.h"
#include "7zip/UI/Common/ZipRegistry.h"
#include "7zip/UI/FileManager/FormatUtils.h"
#include "7zip/UI/FileManager/LangUtils.h"
#include "7zip/UI/FileManager/OverwriteDialogRes.h"
#include "7zip/UI/FileManager/PropertyNameRes.h"
#include "7zip/UI/FileManager/ViewSettings.h"
#include "7zip/UI/FileManager/resource.h"
#include "7zip/UI/FileManager/resourceGui.h"

#include "7zip/UI/Common/ArchiveName.h"
#include "CompressCall.h"
#include "FsFolder.h"
#include "CopyDialog.h"
#include "DragFolder.h"
#include "ExtractCallback.h"
#include "HashGUI.h"
#include "ListFormat.h"
#include "Messages.h"
#include "QtConv.h"

#include <algorithm>

#include <QDir>
#include <QFile>
#include <QItemSelectionModel>
#include <QTemporaryDir>
#include <QMessageBox>

using namespace NWindows;
using namespace NFile;
using namespace NDir;
using namespace NName;

// ---------- CPanelCopyThread (copied) ----------

// 7zfm-qt: extracts dragged files into the reads of the program that copies
// them (DragFolder.h)
class CDragFeed Z7_final: public IZ7QtFileFeed
{
  class CStream Z7_final: public ISequentialOutStream, public CMyUnknownImp
  {
    Z7_COM_UNKNOWN_IMP_1(ISequentialOutStream)
  public:
    DragFolder::Feed *Feed;
    STDMETHOD(Write)(const void *data, UInt32 size, UInt32 *processedSize) noexcept Z7_override
    {
      if (processedSize)
        *processedSize = 0;
      if (!Feed->Write(data, size))
        return E_ABORT;
      if (processedSize)
        *processedSize = size;
      return S_OK;
    }
  };
public:
  DragFolder::Feed Feed;
  int Item = -1;    // the only one to extract, or -1
  bool WasGiven = false;
  CDragFeed(int id, const std::function<bool()> &stop): Feed(id, stop) {}

  HRESULT OpenFile(const UString &path, ISequentialOutStream **stream) Z7_override
  {
    const int item = Item >= 0 ? Item : Feed.Find(QFile::encodeName(ToQ(path)).toStdString());
    if (item < 0)
      return S_OK;
    Feed.Begin(item);
    if (!Feed.IsOpen())
      return S_OK;
    WasGiven = true;
    CStream *s = new CStream;
    CMyComPtr<ISequentialOutStream> s2 = s;
    s->Feed = &Feed;
    *stream = s2.Detach();
    return S_OK;
  }
  void CloseFile(bool ok) Z7_override { Feed.End(ok); }
};

class CPanelCopyThread: public CProgressThreadVirt
{
  bool ResultsWereShown;
  bool NeedShowRes;

  HRESULT ProcessVirt() Z7_override;
  virtual void ProcessWasFinished_GuiVirt() Z7_override;
  HRESULT FeedDrag(const CDragItems &drag);
public:
  const CCopyToOptions *options;
  const UStringVector *CopyFrom_Paths;
  CMyComPtr<IFolderOperations> FolderOperations;
  CRecordVector<UInt32> Indices;
  CExtractCallbackImp *ExtractCallbackSpec;
  CMyComPtr<IFolderOperationsExtractCallback> ExtractCallback;

  CHashBundle Hash;

  void ShowFinalResults();

  CPanelCopyThread():
    ResultsWereShown(false),
    NeedShowRes(false),
    CopyFrom_Paths(NULL)
    {}
};

void CPanelCopyThread::ShowFinalResults()
{
  if (NeedShowRes)
  if (!ResultsWereShown)
  {
    ResultsWereShown = true;
    ShowHashResults(Hash, NULL);
  }
}

void CPanelCopyThread::ProcessWasFinished_GuiVirt()
{
  ShowFinalResults();
}

HRESULT CPanelCopyThread::FeedDrag(const CDragItems &drag)
{
  CDragFeed feed(drag.Id, [this]() { return Sync.CheckStop() != S_OK; });
  ExtractCallbackSpec->FileFeed = &feed;
  struct CReset { CExtractCallbackImp *C; ~CReset() { C->FileFeed = NULL; } } reset = {ExtractCallbackSpec};

  int item = feed.Feed.NextWanted();
  if (item < 0)
    return Sync.CheckStop();
  if (drag.OneGo)
  {
    const HRESULT res = FolderOperations->CopyTo(BoolToInt(false),
        Indices.ConstData(), Indices.Size(), BoolToInt(false), BoolToInt(false),
        options->folder, ExtractCallback);
    if (feed.Feed.WasAbandoned())
      return S_OK;
    RINOK(res)
    // whatever has to be read once more
    item = feed.Feed.NextWanted();
  }
  for (; item >= 0; item = feed.Feed.NextWanted())
  {
    const CDragItems::CRef &ref = drag.Refs[(size_t)item];
    CMyComPtr<IFolderOperations> ops;
    ref.Folder.QueryInterface(IID_IFolderOperations, &ops);
    if (!ops)
      return E_NOTIMPL;
    feed.Item = item;
    feed.WasGiven = false;
    const HRESULT res = ops->CopyTo(BoolToInt(false), &ref.Index, 1,
        BoolToInt(false), BoolToInt(false), options->folder, ExtractCallback);
    if (feed.Feed.WasAbandoned())
      return S_OK;
    RINOK(res)
    if (!feed.WasGiven)
    {
      feed.Feed.Begin(item);
      if (feed.Feed.IsOpen())
        feed.Feed.End(false);
    }
  }
  return Sync.CheckStop();
}

HRESULT CPanelCopyThread::ProcessVirt()
{
  HRESULT result2;

  if (options->drag)
    return FeedDrag(*options->drag);
  if (CopyFrom_Paths)
  {
    result2 = NFsFolder::CopyFileSystemItems(
        *CopyFrom_Paths,
        us2fs(options->folder),
        options->moveMode,
        (IFolderOperationsExtractCallback *)ExtractCallbackSpec);
  }
  else if (options->testMode)
  {
    CMyComPtr<IArchiveFolder> archiveFolder;
    FolderOperations.QueryInterface(IID_IArchiveFolder, &archiveFolder);
    if (!archiveFolder)
      return E_NOTIMPL;
    CMyComPtr<IFolderArchiveExtractCallback> extractCallback2;
    RINOK(ExtractCallback.QueryInterface(IID_IFolderArchiveExtractCallback, &extractCallback2))
    NExtract::NPathMode::EEnum pathMode =
        NExtract::NPathMode::kCurPaths;
    result2 = archiveFolder->Extract(Indices.ConstData(), Indices.Size(),
        BoolToInt(options->includeAltStreams),
        BoolToInt(options->replaceAltStreamChars),
        pathMode, NExtract::NOverwriteMode::kAsk,
        options->folder, BoolToInt(true), extractCallback2);
  }
  else
    result2 = FolderOperations->CopyTo(
      BoolToInt(options->moveMode),
      Indices.ConstData(), Indices.Size(),
      BoolToInt(options->includeAltStreams),
      BoolToInt(options->replaceAltStreamChars),
      options->folder, ExtractCallback);

  if (result2 == S_OK && !ExtractCallbackSpec->ThereAreMessageErrors)
  {
    if (!options->hashMethods.IsEmpty())
      NeedShowRes = true;
    else if (options->testMode)
    {
      CProgressMessageBoxPair &pair = GetMessagePair(false);
      AddHashBundleRes(pair.Message, Hash);
    }
  }

  return result2;
}

HRESULT Panel::CopyTo(CCopyToOptions &options,
    const CRecordVector<UInt32> &indices,
    UStringVector *messages,
    bool &usePassword, UString &password,
    const UStringVector *filePaths)
{
  IFolderOperations *const folderOperations = options.folderOperations ?
      options.folderOperations : (IFolderOperations *)_folderOperations;
  if (!filePaths)
  if (!folderOperations)
  {
    const UString errorMessage = LangString(IDS_OPERATION_IS_NOT_SUPPORTED);
    if (options.showErrorMessages)
      MessageBox_Error(errorMessage);
    else if (messages)
      messages->Add(errorMessage);
    return E_FAIL;
  }

  HRESULT res = S_OK;

  {
  CPanelCopyThread extracter;

  extracter.ExtractCallbackSpec = new CExtractCallbackImp;
  extracter.ExtractCallback = extracter.ExtractCallbackSpec;
  extracter.ExtractCallbackSpec->Src_Is_IO_FS_Folder = !options.folderOperations && IsFSFolder();
  extracter.options = &options;
  extracter.ExtractCallbackSpec->ProgressDialog = &extracter;
  extracter.CompressingMode = false;
  extracter.WaitMode = options.waitMode;

  extracter.ExtractCallbackSpec->StreamMode = options.streamMode;

  if (indices.Size() == 1 && !options.folderOperations)
  {
    extracter.Hash.FirstFileName = GetItemRelPath(indices[0]);
    extracter.Hash.MainName = extracter.Hash.FirstFileName;
  }

  if (options.VirtFileSystemSpec)
  {
    extracter.ExtractCallbackSpec->VirtFileSystem = options.VirtFileSystemSpec;
    extracter.ExtractCallbackSpec->VirtFileSystemSpec = options.VirtFileSystemSpec;
  }
  extracter.ExtractCallbackSpec->ProcessAltStreams = options.includeAltStreams;

  if (!options.hashMethods.IsEmpty())
  {
    extracter.Hash.SetMethods(EXTERNAL_CODECS_VARS_G options.hashMethods);
    extracter.ExtractCallbackSpec->SetHashMethods(&extracter.Hash);
  }
  else if (options.testMode)
  {
    extracter.ExtractCallbackSpec->SetHashCalc(&extracter.Hash);
  }

  UString title;
  {
    UInt32 titleID = IDS_COPYING;
    if (options.moveMode)
      titleID = IDS_MOVING;
    else if (!options.hashMethods.IsEmpty() && options.streamMode)
    {
      titleID = IDS_CHECKSUM_CALCULATING;
      if (options.hashMethods.Size() == 1)
      {
        const UString &s = options.hashMethods[0];
        if (!s.IsEqualTo("*"))
          title = s;
      }
    }
    else if (options.testMode)
      titleID = IDS_PROGRESS_TESTING;

    if (title.IsEmpty())
      title = LangString(titleID);
  }

  extracter.MainTitle = "7-Zip";
  extracter.MainAddTitle = title + L' ';

  extracter.ExtractCallbackSpec->OverwriteMode = NExtract::NOverwriteMode::kAsk;
  extracter.ExtractCallbackSpec->Init();

  extracter.CopyFrom_Paths = filePaths;
  if (!filePaths)
  {
    extracter.Indices = indices;
    extracter.FolderOperations = folderOperations;
  }

  extracter.ExtractCallbackSpec->PasswordIsDefined = usePassword;
  extracter.ExtractCallbackSpec->Password = password;

  if (options.sync)
    *options.sync = &extracter.Sync;
  const HRESULT createRes = extracter.Create(title, NULL);
  if (options.sync)
    *options.sync = NULL;
  RINOK(createRes)

  if (messages)
    *messages = extracter.Sync.Messages;

  res = extracter.Result_NotShown();

  if (res == S_OK && extracter.ExtractCallbackSpec->IsOK())
  {
    usePassword = extracter.ExtractCallbackSpec->PasswordIsDefined;
    password = extracter.ExtractCallbackSpec->Password;
  }

  extracter.ShowFinalResults();
  }

  return res;
}

// ---------- Copy To / Move To (upstream CApp::OnCopy, one panel) ----------

static void AddSizeValue2(UString &s, UInt64 size)
{
  s += MyFormatNew(IDS_FILE_SIZE, ConvertSizeToString(size));
}

static void AddValuePair1(UString &s, UINT resourceID, UInt64 size)
{
  AddLangString(s, resourceID);
  s += ": ";
  AddSizeValue2(s, size);
  s.Add_LF();
}

static void AddValuePair2(UString &s, UINT resourceID, UInt64 num, UInt64 size)
{
  if (num == 0)
    return;
  AddLangString(s, resourceID);
  s += ": ";
  s += ConvertSizeToString(num);
  if (size != (UInt64)(Int64)-1)
  {
    s += "    ( ";
    AddSizeValue2(s, size);
    s += " )";
  }
  s.Add_LF();
}

static void AddPropValueToSum(IFolderFolder *folder, UInt32 index, PROPID propID, UInt64 &sum)
{
  if (sum == (UInt64)(Int64)-1)
    return;
  NCOM::CPropVariant prop;
  folder->GetProperty(index, propID, &prop);
  UInt64 val = 0;
  if (ConvertPropVariantToUInt64(prop, val))
    sum += val;
  else
    sum = (UInt64)(Int64)-1;
}

UString Panel::GetItemsInfoString(const CRecordVector<UInt32> &indices)
{
  UString info;
  UInt64 numDirs, numFiles, filesSize, foldersSize;
  numDirs = numFiles = filesSize = foldersSize = 0;

  unsigned i;
  for (i = 0; i < indices.Size(); i++)
  {
    const UInt32 index = indices[i];
    if (IsItem_Folder(index))
    {
      AddPropValueToSum(_folder, index, kpidSize, foldersSize);
      numDirs++;
    }
    else
    {
      AddPropValueToSum(_folder, index, kpidSize, filesSize);
      numFiles++;
    }
  }

  AddValuePair2(info, IDS_PROP_FOLDERS, numDirs, foldersSize);
  AddValuePair2(info, IDS_PROP_FILES, numFiles, filesSize);
  int numDefined = ((foldersSize != (UInt64)(Int64)-1) && foldersSize != 0) ? 1: 0;
  numDefined += ((filesSize != (UInt64)(Int64)-1) && filesSize != 0) ? 1: 0;
  if (numDefined == 2)
    AddValuePair1(info, IDS_PROP_SIZE, filesSize + foldersSize);

  info.Add_LF();
  info += _currentFolderPrefix;

  for (i = 0; i < indices.Size() && i < 10; i++)
  {
    info.Add_LF();
    info += "  ";
    const UInt32 index = indices[i];
    info += GetItemRelPath(index);
    if (IsItem_Folder(index))
      info.Add_PathSepar();
  }
  if (i != indices.Size())
  {
    info.Add_LF();
    info += "  ...";
  }
  return info;
}

static void Reduce_Path_To_RealFileSystemPath(UString &path)
{
  const unsigned prefixSize = NName::GetRootPrefixSize(path);

  while (!path.IsEmpty())
  {
    if (NFind::DoesDirExist_FollowLink(us2fs(path)))
    {
      NName::NormalizeDirPathPrefix(path);
      break;
    }
    int pos = path.ReverseFind_PathSepar();
    if (pos < 0)
    {
      path.Empty();
      break;
    }
    path.DeleteFrom((unsigned)(pos + 1));
    if ((unsigned)pos + 1 == prefixSize)
      break;
    path.DeleteFrom((unsigned)pos);
  }
}

void Panel::CopyToPanel(Panel &destPanel, bool move, bool copyToSame)
{
  // upstream CApp::OnCopy(move, copyToSame, srcPanelIndex); srcPanel is *this
  const bool twoPanels = (&destPanel != this);

  if (!_folderOperations)
  {
    MessageBox_Error(LangString(IDS_OPERATION_IS_NOT_SUPPORTED));
    return;
  }

  CRecordVector<UInt32> indices;
  UString destPath;
  bool useDestPanel = false;
  const bool useFullItemPaths = IsFSFolder(); // maybe we need flat also here ??

  {
    if (copyToSame)
    {
      const int focusedItem = FocusedRealIndex();
      if (focusedItem < 0)
        return;
      indices.Add((UInt32)focusedItem);
      // in its own folder, which in the flat view is one below
      destPath = useFullItemPaths ? GetItemRelPath((unsigned)focusedItem) : GetItemName((unsigned)focusedItem);
    }
    else
    {
      Get_ItemIndices_OperSmart(indices);
      if (indices.Size() == 0)
        return;
      RemoveItemsInFolders(indices);
      destPath = destPanel.GetFsPath();
      if (!twoPanels)
        Reduce_Path_To_RealFileSystemPath(destPath);
    }
  }

  UStringVector copyFolders;
  ReadCopyHistory(copyFolders);

  {
    CCopyDialogQt copyDialog;
    copyDialog.Strings = copyFolders;
    copyDialog.Value = destPath;
    LangString(move ? IDS_MOVE : IDS_COPY, copyDialog.Title);
    LangString(move ? IDS_MOVE_TO : IDS_COPY_TO, copyDialog.Static);
    copyDialog.Info = GetItemsInfoString(indices);
    if (!RunCopyDialog(this, copyDialog))
      return;
    destPath = copyDialog.Value;
  }

  {
    if (destPath.IsEmpty())
    {
      MessageBox_Error(LangString(IDS_OPERATION_IS_NOT_SUPPORTED));
      return;
    }

    // upstream CorrectFsPath(); on POSIX: "~/" and paths relative to this panel
    if (destPath.IsPrefixedBy(L"~/"))
    {
      destPath.Delete(0);
      destPath.Insert(0, ToU(QDir::homePath()));
    }
    if (!NName::IsAbsolutePath(destPath))
      destPath.Insert(0, GetFsPath());

    bool possibleToUseDestPanel = false;

    if (AreEqual_FilePaths_UString(destPath, destPanel.GetFsPath()))
    {
      if (!twoPanels || AreEqual_FilePaths_UString(destPath, GetFsPath()))
      {
        MessageBox_Error(UString(L"Cannot copy files onto itself"));
        return;
      }
      if (destPanel._folderOperations)
        possibleToUseDestPanel = true;
    }

    bool destIsFsPath = false;

    if (possibleToUseDestPanel)
    {
      if (destPanel.IsFSFolder())
        destIsFsPath = true;
      else if (destPanel.IsFSDrivesFolder() || destPanel.IsRootFolder())
      {
        MessageBox_Error(LangString(IDS_OPERATION_IS_NOT_SUPPORTED));
        return;
      }
    }
    else
    {
      if (indices.Size() == 1 &&
        !destPath.IsEmpty() && !IS_PATH_SEPAR(destPath.Back()))
      {
        const int pos = destPath.ReverseFind_PathSepar();
        if (pos < 0)
        {
          MessageBox_Error(LangString(IDS_OPERATION_IS_NOT_SUPPORTED));
          return;
        }
        const UString prefix = destPath.Left((unsigned)(pos + 1));
        if (!CreateComplexDir(us2fs(prefix)))
        {
          MessageBox_Error(prefix + L"\n" + HResultToMessage(GetLastError_noZero_HRESULT()));
          return;
        }
      }
      else
      {
        NName::NormalizeDirPathPrefix(destPath);
        if (!CreateComplexDir(us2fs(destPath)))
        {
          MessageBox_Error(destPath + L"\n" + HResultToMessage(GetLastError_noZero_HRESULT()));
          return;
        }
      }
      destIsFsPath = true;
    }

    if (!destIsFsPath)
      useDestPanel = true;

    AddUniqueStringToHeadOfList(copyFolders, destPath);
    while (copyFolders.Size() > 20)
      copyFolders.DeleteBack();
    SaveCopyHistory(copyFolders);
  }

  const bool useSrcPanel = !useDestPanel || !IsFSFolder();

  const bool useTemp = useSrcPanel && useDestPanel;
  if (useTemp && !twoPanels)
  {
    MessageBox_Error(LangString(IDS_OPERATION_IS_NOT_SUPPORTED));
    return;
  }

  // archive -> archive goes through a temp folder (upstream 7zE*)
  std::shared_ptr<QTemporaryDir> tempDirectory;
  UString tempDirPrefix;
  if (useTemp)
  {
    tempDirectory = CreateTempDir();
    if (!tempDirectory)
    {
      MessageBox_Error_HRESULT(E_FAIL);
      return;
    }
    tempDirPrefix = ToU(tempDirectory->path());
    NName::NormalizeDirPathPrefix(tempDirPrefix);
  }

  CSelectedState srcSelState;
  CSelectedState destSelState;
  SaveSelectedState(srcSelState);
  destPanel.SaveSelectedState(destSelState);

  HRESULT result = S_OK;

  if (useSrcPanel)
  {
    CCopyToOptions options;
    options.folder = useTemp ? tempDirPrefix : destPath;
    options.moveMode = move;
    options.includeAltStreams = true;
    options.replaceAltStreamChars = false;
    options.showErrorMessages = true;

    bool usePassword = false;
    UString password;
    if (!_parentFolders.isEmpty())
    {
      usePassword = _parentFolders.back().UsePassword;
      password = _parentFolders.back().Password;
    }
    result = CopyTo(options, indices, NULL, usePassword, password);
    if (!_parentFolders.isEmpty() && result == S_OK)
    {
      _parentFolders.back().UsePassword = usePassword;
      _parentFolders.back().Password = password;
    }
  }

  if (result == S_OK && useDestPanel)
  {
    UStringVector filePaths;
    UString folderPrefix;

    if (useTemp)
      folderPrefix = tempDirPrefix;
    else
      folderPrefix = GetFsPath();

    filePaths.ClearAndReserve(indices.Size());

    FOR_VECTOR (i, indices)
    {
      const UInt32 index = indices[i];
      UString s;
      if (useFullItemPaths)
        s = GetItemRelPath(index);
      else
        s = GetItemName(index);
      filePaths.AddInReserved(s);
    }

    // upstream destPanel.CopyFrom()
    CFolderOpPassword pw = destPanel.CurrentPassword();
    UStringVector messages;
    result = FolderOp_CopyFrom(destPanel._folderOperations, move, folderPrefix, filePaths, pw, &messages);
    destPanel.StorePassword(pw);
    if (result != S_OK && !messages.IsEmpty())
      result = E_FAIL;  // already shown
  }

  if (result != S_OK)
  {
    if (result != E_ABORT && result != E_FAIL)
      MessageBox_Error_HRESULT(result);
  }

  if (copyToSame || move)
  {
    RefreshListCtrl(srcSelState);
  }

  if (!copyToSame)
  {
    destPanel.RefreshListCtrl(destSelState);
    _selection->clearSelection();
  }

  FocusList();
}

void Panel::OpenSubFolderIn(Panel &destPanel)
{
  // upstream CApp::OnSetSubFolder binds the other panel to the folder object
  // of this one; here the other panel opens the path itself, so each panel
  // keeps its own archive objects
  const int focusedItem = FocusedRealIndex();
  if (focusedItem < 0)
    return;
  if (!IsItem_Folder((unsigned)focusedItem))
    return;
  UString path = GetFsPath() + GetItemRelPath((unsigned)focusedItem);
  path.Add_PathSepar();
  destPanel.BindToPathAndRefresh(path);
}

// ---------- Extract / Test ----------

static const char * const kArcExts[] =
{
    "7z"
  , "bz2"
  , "gz"
  , "rar"
  , "zip"
};

static bool IsItArcExt(const UString &ext)
{
  for (unsigned i = 0; i < Z7_ARRAY_SIZE(kArcExts); i++)
    if (ext.IsEqualTo_Ascii_NoCase(kArcExts[i]))
      return true;
  return false;
}

// upstream Explorer/ContextMenu.cpp (also used by ShellCommand.cpp)
UString GetSubFolderNameForExtract(const UString &arcName);
UString GetSubFolderNameForExtract(const UString &arcName)
{
  int dotPos = arcName.ReverseFind_Dot();
  if (dotPos < 0)
    return Get_Correct_FsFile_Name(arcName) + L'~';

  const UString ext = arcName.Ptr((unsigned)dotPos + 1);
  UString res = arcName.Left((unsigned)dotPos);
  res.TrimRight();
  dotPos = res.ReverseFind_Dot();
  if (dotPos > 0)
  {
    const UString ext2 = res.Ptr((unsigned)dotPos + 1);
    if ((ext.IsEqualTo_Ascii_NoCase("001") && IsItArcExt(ext2))
        || (ext.IsEqualTo_Ascii_NoCase("rar") &&
          (  ext2.IsEqualTo_Ascii_NoCase("part001")
          || ext2.IsEqualTo_Ascii_NoCase("part01")
          || ext2.IsEqualTo_Ascii_NoCase("part1"))))
      res.DeleteFrom((unsigned)dotPos);
    res.TrimRight();
  }
  return Get_Correct_FsFile_Name(res);
}

static UString GetSubFolderNameForExtract2(const UString &arcPath)
{
  int slashPos = arcPath.ReverseFind_PathSepar();
  UString s;
  UString name = arcPath;
  if (slashPos >= 0)
  {
    s = arcPath.Left((unsigned)(slashPos + 1));
    name = arcPath.Ptr((unsigned)(slashPos + 1));
  }
  s += GetSubFolderNameForExtract(name);
  return s;
}

void Panel::GetFilePaths(const CRecordVector<UInt32> &indices, UStringVector &paths, bool allowFolders) const
{
  paths.ClearAndReserve(indices.Size());
  UString prefix = GetFsPath();
  FOR_VECTOR (i, indices)
  {
    const UInt32 index = indices[i];
    if (!allowFolders && IsItem_Folder(index))
    {
      paths.Clear();
      break;
    }
    paths.AddInReserved(prefix + GetItemRelPath(index));
  }
}

void Panel::GetSelectedFsPaths(UStringVector &paths, bool outermost) const
{
  paths.Clear();
  if (!IsFSFolder())
    return;
  // as listed: a folder's own order is any (sorted on Windows)
  QModelIndexList rows = _selection->selectedRows();
  std::sort(rows.begin(), rows.end());
  CRecordVector<UInt32> indices;
  for (const QModelIndex &i : rows)
    if (!_model->IsParentRow(i.row()))
      indices.Add(_model->RealIndex(i.row()));
  if (outermost)
    RemoveItemsInFolders(indices);
  GetFilePaths(indices, paths, true);
}

void Panel::ExtractArchives()
{
  if (!_parentFolders.isEmpty())
  {
    // upstream's _panelCallback->OnCopy(): to the other panel, if shown
    emit CopyRequested();
    return;
  }
  CRecordVector<UInt32> indices;
  Get_ItemIndices_Operated(indices);
  UStringVector paths;
  GetFilePaths(indices, paths);
  if (indices.IsEmpty() || paths.IsEmpty() || !IsFSFolder())
  {
    MessageBox_Error(LangString(IDS_SELECT_FILES));
    return;
  }
  UString outFolder = GetFsPath();
  if (indices.Size() == 1)
    outFolder += GetSubFolderNameForExtract2(GetItemRelPath(indices[0]));
  else
    outFolder.Add_Char('*');
  outFolder.Add_PathSepar();

  ::ExtractArchives(paths, outFolder
      , true   // showDialog
      , false  // elimDup
      , (UInt32)(Int32)-1
      );
  RefreshListCtrl_SaveFocused();
}

// upstream CPanel::AddToArchive
void Panel::AddToArchive()
{
  if (!_parentFolders.isEmpty() || !IsFSFolder())
  {
    MessageBox_Error(LangString(IDS_OPERATION_IS_NOT_SUPPORTED));
    return;
  }
  CRecordVector<UInt32> indices;
  Get_ItemIndices_Operated(indices);
  if (indices.Size() == 0)
  {
    MessageBox_Error(LangString(IDS_SELECT_FILES));
    return;
  }
  RemoveItemsInFolders(indices);
  const UString destCurDirPrefix = GetFsPath();
  UStringVector names;
  GetFilePaths(indices, names, true);
  UString baseName;
  const UString arcName = CreateArchiveName(names,
      false, // isHash
      NULL,  // CFileInfo *fi
      baseName);
  CompressFiles(destCurDirPrefix, arcName, L"",
      true,   // addExtension
      names,
      false,  // email
      true,   // showDialog
      false); // waitFinish
  RefreshListCtrl_SaveFocused();
}

void Panel::TestArchives()
{
  CRecordVector<UInt32> indices;
  Get_ItemIndices_OperSmart(indices);
  CMyComPtr<IArchiveFolder> archiveFolder;
  _folder.QueryInterface(IID_IArchiveFolder, &archiveFolder);
  if (archiveFolder)
  {
    CCopyToOptions options;
    options.streamMode = true;
    options.showErrorMessages = true;
    options.testMode = true;

    UStringVector messages;
    bool usePassword = false;
    UString password;
    if (!_parentFolders.isEmpty())
    {
      usePassword = _parentFolders.back().UsePassword;
      password = _parentFolders.back().Password;
    }
    HRESULT res = CopyTo(options, indices, &messages, usePassword, password);
    if (res != S_OK)
    {
      if (res != E_ABORT && messages.IsEmpty())
        MessageBox_Error_HRESULT(res);
    }
    return;
  }

  if (!IsFSFolder())
  {
    MessageBox_Error(LangString(IDS_OPERATION_IS_NOT_SUPPORTED));
    return;
  }
  UStringVector paths;
  GetFilePaths(indices, paths);
  if (paths.IsEmpty())
  {
    MessageBox_Error(LangString(IDS_SELECT_FILES));
    return;
  }
  ::TestArchives(paths);
}
