// NetworkFolder.cpp

#include "NetworkFolder.h"

#include "Common/ComTry.h"
#include "Windows/PropVariant.h"

#include "7zip/PropID.h"

#include "FmProgress.h"
#include "RootFolder.h"

using namespace NWindows;

static const PROPID kNetProps[] =
{
  kpidName,
  kpidPath
};

bool CNetworkFolder::Find()
{
  CObjectVector<CNetworkPlace> items;
  if (!g_UiHooks || !g_UiHooks->FindNetworkPlaces(_url, items))
    return false;
  _items = items;
  return true;
}

HRESULT CNetworkFolder::Init(const UString &url)
{
  _url = url;
  _isLoaded = Find();
  return _isLoaded ? S_OK : E_ABORT;
}

Z7_COM7F_IMF(CNetworkFolder::LoadItems())
{
  COM_TRY_BEGIN
  if (!_isLoaded)
    Find();
  _isLoaded = false;
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CNetworkFolder::GetNumberOfItems(UInt32 *numItems))
{
  *numItems = _items.Size();
  return S_OK;
}

Z7_COM7F_IMF(CNetworkFolder::GetProperty(UInt32 index, PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NCOM::CPropVariant prop;
  if (index >= _items.Size())
    return E_INVALIDARG;
  switch (propID)
  {
    case kpidIsDir: prop = true; break;
    case kpidName: prop = _items[index].Name; break;
    case kpidPath: prop = _items[index].Url; break;
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}

// the panel opens (kpidPath) instead
Z7_COM7F_IMF(CNetworkFolder::BindToFolder(UInt32 /* index */, IFolderFolder **resultFolder))
{
  *resultFolder = NULL;
  return E_NOTIMPL;
}

Z7_COM7F_IMF(CNetworkFolder::BindToFolder(const wchar_t * /* name */, IFolderFolder **resultFolder))
{
  *resultFolder = NULL;
  return E_NOTIMPL;
}

Z7_COM7F_IMF(CNetworkFolder::BindToParentFolder(IFolderFolder **resultFolder))
{
  *resultFolder = NULL;
  // the network would have to be searched again for a server's parent
  CRootFolder *rootSpec = new CRootFolder;
  CMyComPtr<IFolderFolder> root = rootSpec;
  rootSpec->Init();
  *resultFolder = root.Detach();
  return S_OK;
}

Z7_COM7F_IMF(CNetworkFolder::GetNumberOfProperties(UInt32 *numProperties))
{
  *numProperties = Z7_ARRAY_SIZE(kNetProps);
  return S_OK;
}

Z7_COM7F_IMF(CNetworkFolder::GetPropertyInfo(UInt32 index, BSTR *name, PROPID *propID, VARTYPE *varType))
{
  if (index >= Z7_ARRAY_SIZE(kNetProps))
    return E_INVALIDARG;
  *propID = kNetProps[index];
  *varType = k7z_PROPID_To_VARTYPE[(unsigned)*propID];
  *name = NULL;
  return S_OK;
}

Z7_COM7F_IMF(CNetworkFolder::GetFolderProperty(PROPID propID, PROPVARIANT *value))
{
  NCOM::CPropVariant prop;
  switch (propID)
  {
    case kpidType: prop = "NetFolder"; break;
    case kpidPath: if (_url.IsEmpty()) prop = Z7QT_NETWORK_PATH; else prop = _url; break;
  }
  prop.Detach(value);
  return S_OK;
}
