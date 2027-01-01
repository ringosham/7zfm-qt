// FsFolder.h -- POSIX file-system folder (replaces upstream FSFolder.cpp,
// which is built on NT APIs). Same folder protocol as upstream: kpidType is
// "FSFolder", kpidPath is the directory with a trailing '/'.

#ifndef Z7QT_FS_FOLDER_H
#define Z7QT_FS_FOLDER_H

#include "Common/MyCom.h"
#include "Common/MyString.h"
#include "Common/MyVector.h"

#include "7zip/UI/FileManager/IFolder.h"

#include "FsComments.h"

#include <sys/types.h>
#include <time.h>

#include <deque>
#include <functional>
#include <string>
#include <unordered_map>

namespace NFsFolder {

struct CItem
{
  int Parent = -1;  // in (_prefixes), for the flat view
  FString Name;
  UString UName;
  UInt64 Size;
  UInt64 INode;
  UInt32 Mode;      // lstat() mode
  UInt32 NumLinks;
  uid_t Uid;
  gid_t Gid;
  timespec MTime;
  timespec ATime;
  timespec ChangeTime;
  timespec BirthTime;
  bool BirthTime_Defined;
  bool IsDir;       // follows symlinks, so links to dirs can be entered
  bool IsLink;
  // upstream CDirItem's, set by CalcItemFullSize(); (Size) is then the
  // size of the files in the folder
  bool FolderStat_Defined = false;
  UInt64 NumFolders = 0;
  UInt64 NumFiles = 0;
};

// a folder below this one, in the flat view: its path from here, with the
// trailing '/'
struct CPrefix
{
  FString Name;
  UString UName;
};

// gets the folder being read and the number of items so far; what it returns,
// if not S_OK, ends LoadItems()
typedef std::function<HRESULT(const FString &path, UInt64 numItems)> CLoadProgress;

class CFsFolder Z7_final:
  public IFolderFolder,
  public IFolderGetItemName,
  public IFolderClone,
  public IFolderWasChanged,
  public IFolderOperations,
  public IFolderCalcItemFullSize,
  public IFolderSetFlatMode,
  public CMyUnknownImp
{
  Z7_COM_UNKNOWN_IMP_7(IFolderFolder, IFolderGetItemName, IFolderClone, IFolderWasChanged, IFolderOperations, IFolderCalcItemFullSize, IFolderSetFlatMode)
  Z7_IFACE_COM7_IMP(IFolderFolder)
  Z7_IFACE_COM7_IMP(IFolderGetItemName)
  Z7_IFACE_COM7_IMP(IFolderClone)
  Z7_IFACE_COM7_IMP(IFolderWasChanged)
  Z7_IFACE_COM7_IMP(IFolderOperations)
  Z7_IFACE_COM7_IMP(IFolderCalcItemFullSize)
  Z7_IFACE_COM7_IMP(IFolderSetFlatMode)

  FString _path;          // with trailing '/'
  std::deque<CItem> _items;
  std::deque<CPrefix> _prefixes;
  bool _flatMode = false;
  timespec _dirMTime;
  CComments _comments;
  bool _commentsAreLoaded = false;

  // upstream's _findChangeNotification: an inotify instance for this folder,
  // from the first LoadItems() on
  int _notifyFd = -1;
  int _notifyWatch = -1;
  bool _isGone = false;      // the last LoadItems() or WasChanged() didn't find it
  bool _keepStats = false;   // the next LoadItems() is for a WasChanged()
  // of the flat view's items; with too many, its changes aren't looked for
  bool _isTree = false;
  bool _isBigTree = false;
  void StartNotify();
  bool ReadNotify();
  struct CLoad;
  HRESULT LoadDir(CLoad &load, int parent);
  FString GetRelPath(const CItem &item) const;
public:
  ~CFsFolder();
  // path: absolute directory path; a trailing '/' is added if missing.
  HRESULT Init(const FString &path);
  const FString &GetPath() const { return _path; }
  const CItem &GetItem(UInt32 index) const { return _items[index]; }
  bool IsFlat() const { return _flatMode; }
  // LoadItems(), for a thread. If it is stopped, the items stay as they were.
  HRESULT LoadItemsWithProgress(const CLoadProgress &progress);
};

bool FillItem(int dirFd, const char *name, CItem &item);

// upstream NFsFolder::CopyFileSystemItems (FSFolderCopy.cpp): copy or move
// file-system items (full paths) into destDir, asking via callback->AskWrite.
HRESULT CopyFileSystemItems(
    const UStringVector &itemsPaths,
    const FString &destDirPrefix,
    bool moveMode,
    IFolderOperationsExtractCallback *callback);

}

#endif
