// FreeSpace.h -- 7zfm-qt: asks before extracting a file that is larger than
// the volume's free space.
//
// Upstream never compares the two. Its Windows build sets a file's length
// before writing it, so an error shows at once; on Linux that makes a sparse
// file and always succeeds, and the disk fills up with part of the file.
// It's a question and not an error: a file system that compresses (Btrfs,
// ZFS) may still hold the file.

#ifndef Z7QT_FREE_SPACE_H
#define Z7QT_FREE_SPACE_H

#include "Common/MyString.h"
#include "Common/MyWindows.h"

// implemented by the extraction callback of the UI (fm/ExtractCallback.cpp);
// without it, nothing is asked
extern const GUID IID_IZ7QtFreeSpaceCallback;
class IZ7QtFreeSpaceCallback: public IUnknown
{
public:
  // S_OK to write the file anyway, E_ABORT to stop. (free) counts the space
  // that a file being replaced gives back.
  virtual HRESULT AskFreeSpace(const FString &path, UInt64 size, UInt64 free) = 0;
};

// Before (path) is created with (size) bytes. (replaces): the file now there
// is deleted first. S_OK if it fits, if the volume doesn't tell its free
// space (some FUSE file systems), or if the user goes on.
// Z7QT_FREE_SPACE=<bytes> in the environment stands in for the volume's free
// space (for tests).
HRESULT Z7Qt_CheckFreeSpace(IUnknown *callback, const FString &path, UInt64 size, bool replaces);

#endif
