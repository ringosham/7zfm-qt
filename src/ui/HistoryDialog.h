// HistoryDialog.h -- View > Folders History (upstream CPanel::FoldersHistory
// and its ListViewDialog.cpp)

#ifndef Z7QT_HISTORY_DIALOG_H
#define Z7QT_HISTORY_DIALOG_H

#include <QStringList>

class QWidget;

// Takes the deleted ones out of (folders), also if none is chosen.
// True if one is to be opened: (folder), which is empty for the root folder.
bool ShowHistoryDialog(QWidget *parent, QStringList &folders, QString &folder);

#endif
