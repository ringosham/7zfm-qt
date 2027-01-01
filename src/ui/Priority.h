// Priority.h -- the progress window's Background and Foreground buttons.

#ifndef Z7QT_PRIORITY_H
#define Z7QT_PRIORITY_H

// false if there is no way to get a lowered priority back
bool CanSetBackgroundPriority();

// of this process, against the other programs'
void SetBackgroundPriority(bool background);

#endif
