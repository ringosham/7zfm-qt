// NetworkFolder.h -- "Network" in the "Computer" folder (upstream
// NetFolder.cpp, which asks Windows for its network's servers and shares).
//
// It has the servers that announce themselves, and for some of them a folder
// of their shares. Its items are addresses (smb://server/), which the panel
// opens through the desktop's kio-fuse or GVfs (src/ui/Network.cpp); from
// there on they are ordinary folders.

#ifndef Z7QT_NETWORK_FOLDER_H
#define Z7QT_NETWORK_FOLDER_H

#include "Common/MyCom.h"
#include "Common/MyString.h"
#include "Common/MyVector.h"

#include "7zip/UI/FileManager/IFolder.h"

#define Z7QT_NETWORK_PATH "network:/"

struct CNetworkPlace
{
  UString Name;
  UString Url;
};

class CNetworkFolder Z7_final:
  public IFolderFolder,
  public CMyUnknownImp
{
  Z7_COM_UNKNOWN_IMP_1(IFolderFolder)
  Z7_IFACE_COM7_IMP(IFolderFolder)

  UString _url;                 // the server; empty for the network
  CObjectVector<CNetworkPlace> _items;
  bool _isLoaded = false;       // by Init(), for the first LoadItems()
  bool Find();
public:
  // looks for the items; E_ABORT if that failed, which was shown then
  HRESULT Init(const UString &url);
};

#endif
