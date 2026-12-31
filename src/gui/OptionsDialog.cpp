// OptionsDialog.cpp -- upstream FileManager/OptionsDialog.cpp. The System
// (file associations) and 7-Zip (Explorer context menu) pages configure
// Windows shell integration and are left out.

#include "Windows/Control/Dialog.h"
#include "Windows/Control/PropertyPage.h"

#include "7zip/UI/FileManager/EditPage.h"
#include "7zip/UI/FileManager/EditPageRes.h"
#include "7zip/UI/FileManager/FoldersPage.h"
#include "7zip/UI/FileManager/FoldersPageRes.h"
#include "7zip/UI/FileManager/LangPage.h"
#include "7zip/UI/FileManager/LangPageRes.h"
#include "7zip/UI/FileManager/LangUtils.h"
#include "7zip/UI/FileManager/SettingsPage.h"
#include "7zip/UI/FileManager/SettingsPageRes.h"
#include "7zip/UI/FileManager/resource.h"

using namespace NWindows;

// 7zfm-qt: these do nothing here. The checkboxes keep what is saved.
class CSettingsPage2: public CSettingsPage
{
  bool OnMessage(UINT message, WPARAM wParam, LPARAM lParam) Z7_override
  {
    const bool res = CSettingsPage::OnMessage(message, wParam, lParam);
    if (message == WM_INITDIALOG)
    {
      EnableItem(IDX_SETTINGS_SHOW_REAL_FILE_ICONS, false);
      EnableItem(IDX_SETTINGS_ALTERNATIVE_SELECTION, false);
      EnableItem(IDX_SETTINGS_SHOW_SYSTEM_MENU, false);
    }
    return res;
  }
};

// returns true if the user pressed OK or Apply; langWasChanged then says
// whether the Language page was applied (upstream reloads menus, toolbars
// and panels then; MainWindow does that)
bool OptionsDialog(bool &langWasChanged);
bool OptionsDialog(bool &langWasChanged)
{
  CFoldersPage foldersPage;
  CEditPage editPage;
  CSettingsPage2 settingsPage;
  CLangPage langPage;

  CObjectVector<NControl::CPageInfo> pages;
  const UINT pageIDs[] = {
      IDD_SETTINGS,
      IDD_FOLDERS,
      IDD_EDIT,
      IDD_LANG };
  NControl::CPropertyPage *pagePointers[] = { &settingsPage, &foldersPage, &editPage, &langPage };

  for (unsigned i = 0; i < Z7_ARRAY_SIZE(pageIDs); i++)
  {
    NControl::CPageInfo &page = pages.AddNew();
    page.ID = pageIDs[i];
    #ifdef Z7_LANG
    LangString_OnlyFromLangFile(page.ID, page.Title);
    #endif
    page.Page = pagePointers[i];
  }
  const INT_PTR res = NControl::MyPropertySheet(pages, NULL, LangString(IDS_OPTIONS));
  langWasChanged = langPage.LangWasChanged;
  return res != -1 && res != 0;
}

// FileManager/FM.cpp: large pages need privileges on Windows; 7zfm-qt does
// not use them.
bool IsLargePageSupported();
bool IsLargePageSupported() { return false; }
