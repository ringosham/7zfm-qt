// TempFilesDialog.h -- Tools > Delete Temporary Files (upstream's
// BrowseDialog2.cpp): what crashed or still running programs left.

#ifndef Z7QT_TEMP_FILES_DIALOG_H
#define Z7QT_TEMP_FILES_DIALOG_H

#include "Common/MyString.h"

#include <functional>

class QWidget;

// (openOutside): opens a file or a folder with the desktop's program.
// Returns the folder or file to open in the panel, or an empty string.
UString ShowTempFilesDialog(QWidget *parent, const std::function<void(const UString &path)> &openOutside);

#endif
