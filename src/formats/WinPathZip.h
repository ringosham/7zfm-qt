// WinPathZip.h -- 7zfm-qt: '\' as a folder separator in zip files (see
// WinPathZip.cpp).

#ifndef Z7QT_WIN_PATH_ZIP_H
#define Z7QT_WIN_PATH_ZIP_H

#include "Common/MyWindows.h"

class CCodecs;

// After CCodecs::Load(): makes the zip format's reader turn '\' into '/' in
// item paths. Every place that loads codecs calls it, so browsing,
// extracting and 7zG commands all see the same paths.
void Z7Qt_FixWinPathFormats(CCodecs *codecs);

// The zip reader's own interface (7zfm-qt's, not 7-Zip's), for the panel's
// notice: items made on Unix may hold '\' as a character of their names.
// They are shown as folders like the others unless kept.
extern const GUID IID_IZ7QtZipBackslashes;
class IZ7QtZipBackslashes: public IUnknown
{
public:
  // an item made on Unix has '\' in its path (after Open)
  virtual bool HasUnixBackslashes() = 0;
  // keep '\' in those items' names, as upstream's Linux build does
  virtual void SetKeepUnixBackslashes(bool keep) = 0;
};

#endif
