// DragFolder.h -- the files of a drag out of an archive, in a FUSE folder.
//
// A drag only hands over paths, which most file managers read before the drop
// or won't wait for. So the paths name files in a read-only FUSE folder that
// are there at once. When a program first opens one of them, the archive is
// extracted straight into its reads: the copy that it writes is the only one.
// What an archive gives in another order than it is read waits in memory, or
// in a temp file if it's large.

#ifndef Z7QT_DRAG_FOLDER_H
#define Z7QT_DRAG_FOLDER_H

#include <QString>

#include <functional>
#include <string>
#include <vector>

#include <sys/types.h>

namespace DragFolder {

struct Item
{
  std::string path;       // relative to the drag's folder
  std::string link;       // a symbolic link's target, if it's known
  bool isLink = false;
  bool isDir = false;
  bool sizeKnown = false;
  unsigned long long size = 0;
  long long mtime = 0;    // seconds since 1970, 0: unknown
  long mtimeNs = 0;
  mode_t mode = 0;        // permissions, 0: unknown
  // Where the archive has it. Folders are listed in this order, as programs
  // mostly copy files in the order that they find them.
  unsigned order = 0;
};

// Whether a symbolic link leads out of the dragged folder that it's in
bool LeadsOut(const std::string &path, const std::string &link);

// A new folder with the dragged items; inside dragged folders nothing is
// known yet. `serve` is called in the main thread when a program needs more
// than that: it has to call SetItems, or SetFiles if the items have to be
// extracted to `files` first, then to run Feed's functions, then JobEnded.
// Returns the folder's path, or an empty string if FUSE can't be used.
QString Add(const std::vector<Item> &items, const QString &files,
    const std::function<void(int id)> &serve, int &id);

// all items; their indices are used below. Folders come before their content
void SetItems(int id, const std::vector<Item> &items);
bool HasItems(int id);
// everything is in the folder `files` now, or couldn't be extracted
void SetFiles(int id, bool ok);
void JobEnded(int id, bool ok);

// The extraction's side, in its thread. `stop` tells whether the user stopped
// it.
class Feed
{
public:
  Feed(int id, const std::function<bool()> &stop): _id(id), _stop(stop) {}
  // the next item that a program waits for, or -1 if none did for a while
  int NextWanted();
  // the item with this path, or -1 if it isn't to be extracted (again)
  int Find(const std::string &path);
  void Begin(int item);
  bool Write(const void *data, size_t size);   // false: stop. Then either
  // the user stopped it, or this says that nothing reads the files any more:
  bool WasAbandoned() const { return _wasAbandoned; }
  void End(bool ok);
  bool IsOpen() const { return _item >= 0; }
private:
  int _id;
  std::function<bool()> _stop;
  int _item = -1;
  bool _wasAbandoned = false;
};

// the items were dropped on another program, which copies them from here
void SetCopied(int id);
// it doesn't: the items are extracted to its folder
void SetDirect(int id);

// whether files are being copied from it, as far as can be told: the folder
// is gone when the program ends
bool IsCopying();
bool IsCopying(int id);
// programs may still look at what they have just copied
bool WasJustUsed();
// ends the copies: they get an error
void Stop();
void Unmount();

// tests: what went to temp files so far
unsigned long long SpilledBytes();

}

#endif
