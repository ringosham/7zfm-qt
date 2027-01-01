// LangIds.h -- 7zfm-qt's own string IDs, for the parts upstream 7-Zip
// doesn't have. English is data/lang/7zfm-qt/en.ttt (built into the program
// by tools/gen-lang.py); translations are data/lang/7zfm-qt/<language>.txt,
// read with upstream's language file (src/core/LangUtils.cpp). LangString()
// finds them like upstream's IDs. Keep this list and en.ttt in step.

#ifndef Z7QT_LANG_IDS_H
#define Z7QT_LANG_IDS_H

#define IDS_Z7QT_FIRST                    30000

#define IDS_Z7QT_LINK_RELATIVE            30000
#define IDS_Z7QT_GO_TO_PATH               30001
#define IDS_Z7QT_REVERT                   30002
#define IDS_Z7QT_KEEP_BACKSLASHES         30003
#define IDS_Z7QT_BACKSLASHES_SHOWN        30004
#define IDS_Z7QT_BACKSLASHES_FILES_OPEN   30005
#define IDS_Z7QT_N_OBJECTS                30006
#define IDS_Z7QT_TRASH_FAILED             30007
#define IDS_Z7QT_CANNOT_FIND_FILE         30008
#define IDS_Z7QT_CANNOT_LOAD_CODECS       30009
#define IDS_Z7QT_ABOUT                    30010
#define IDS_Z7QT_BLOCK_DEVICES            30011
#define IDS_Z7QT_CANNOT_CREATE_TEMP       30012
// the .desktop file's GenericName and Comment (tools/gen-menus.py)
#define IDS_Z7QT_DESKTOP_GENERIC_NAME     30013
#define IDS_Z7QT_DESKTOP_COMMENT          30014
#define IDS_Z7QT_NO_FREE_SPACE            30015
#define IDS_Z7QT_NO_AVAHI                 30016

#endif
