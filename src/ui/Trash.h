// Trash.h -- the desktop's trash (freedesktop.org Trash specification).

#ifndef Z7QT_TRASH_H
#define Z7QT_TRASH_H

#include "Common/MyString.h"

// false if the file or folder (a full path) couldn't be moved there: it is
// then still where it was.
bool MoveToTrash(const FString &path);

#endif
