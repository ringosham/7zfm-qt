// FsComments.h -- the comments of ordinary files, in a folder's descript.ion
// (upstream: FSFolder.cpp LoadComments() / SaveComments(), TextPairs.cpp).
//
// Upstream reads the file into a list that ignores the case of names, and
// writes that list back. Here names are case-sensitive, and only the lines of
// the changed item are written anew: the others keep their order, their
// encoding and what other programs put after the comment.

#ifndef Z7QT_FS_COMMENTS_H
#define Z7QT_FS_COMMENTS_H

#include "Common/MyString.h"
#include "Common/MyWindows.h"

#include <string>
#include <unordered_map>

namespace NFsFolder {

class CComments
{
  std::unordered_map<std::string, std::string> _map;  // name -> comment, as bytes
public:
  void Clear() { _map.clear(); }
  // (dirPrefix) has the trailing '/'. None if there is no such file or it
  // isn't text in bytes.
  void Load(const FString &dirPrefix);
  bool Get(const FString &name, UString &comment) const;
  // changes the file; an empty comment removes the item's, and the file once
  // it has none left
  static HRESULT Set(const FString &dirPrefix, const FString &name, const UString &comment);
};

}

#endif
