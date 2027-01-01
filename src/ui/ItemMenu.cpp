// ItemMenu.cpp -- the context menu of the panels' items (upstream
// PanelMenu.cpp CPanel::OnContextMenu / CreateFileMenu, and MyLoadMenu.cpp
// CFileMenu::Load): for files of the file system the "7-Zip" submenu of
// Explorer's menu (Explorer/ContextMenu.cpp), then the File menu's commands.

#include "MainWindow.h"

#include "Common/Common.h"
#include "Windows/FileFind.h"

#include "7zip/UI/Common/ArchiveName.h"
#include "7zip/UI/Explorer/resource.h"
#include "7zip/UI/FileManager/resource.h"

#include "Panel.h"
#include "QtConv.h"
#include "ShellCommand.h"
#include "UiLang.h"

#include <QKeySequence>
#include <QMenu>

UString GetSubFolderNameForExtract(const UString &arcName);  // PanelCopy.cpp

// upstream ContextMenu.cpp: no Extract and Test for these
static const char * const kExtractExcludeExtensions =
  " 3gp"
  " aac ans ape asc asm asp aspx avi awk"
  " bas bat bmp"
  " c cs cls clw cmd cpp csproj css ctl cxx"
  " def dep dlg dsp dsw"
  " eps"
  " f f77 f90 f95 fla flac frm"
  " gif"
  " h hpp hta htm html hxx"
  " ico idl inc ini inl"
  " java jpeg jpg js"
  " la lnk log"
  " mak manifest wmv mov mp3 mp4 mpe mpeg mpg m4a"
  " ofr ogg"
  " pac pas pdf php php3 php4 php5 phptml pl pm png ps py pyo"
  " ra rb rc reg rka rm rtf"
  " sed sh shn shtml sln sql srt swa"
  " tcl tex tiff tta txt"
  " vb vcproj vbs"
  " mkv wav webm wma wv"
  " xml xsd xsl xslt"
  " ";

static bool DoNeedExtract(const UString &path)
{
  const QString name = ToQ(path.Ptr((unsigned)(path.ReverseFind_PathSepar() + 1)));
  const int dot = name.lastIndexOf(QLatin1Char('.'));
  if (dot < 0 || dot == name.size() - 1)
    return true;
  const QString ext = name.mid(dot + 1).toLower();
  return ext.contains(QLatin1Char(' '))
      || !QLatin1String(kExtractExcludeExtensions).contains(QLatin1Char(' ') + ext + QLatin1Char(' '));
}

// upstream MyFormatNew_ReducedName: (id) with the quoted name, shortened
static QString FormatReducedName(UInt32 id, const UString &name)
{
  QString s = ToQ(name);
  if (s.size() > 64)
    s = s.left(32) + QStringLiteral(" ... ") + s.right(32);
  s.replace(QLatin1Char('&'), QLatin1String("&&"));
  s.replace(QLatin1Char('\t'), QLatin1Char(' '));  // Qt shows a shortcut after it
  return UiFormat(id, QLatin1Char('"') + s + QLatin1Char('"'));
}

void MainWindow::Add7ZipMenu(QMenu &menu, Panel *panel, CMenuCommands &commands)
{
  UStringVector paths;
  panel->GetSelectedFsPaths(paths, true);
  if (paths.IsEmpty())
    return;
  NWindows::NFile::NFind::CFileInfo fi0;
  if (!fi0.Find(us2fs(paths[0])))
    return;

  QMenu *sub = menu.addMenu(QStringLiteral("7-Zip"));
  const auto add = [&](const QString &text, const char *shellCommand) {
    commands.insert(sub->addAction(text), [panel, paths, shellCommand]() {
      RunOperation(QLatin1String(shellCommand), UStringVector(), paths);
      panel->RefreshListCtrl_SaveFocused();
    });
  };

  bool needExtract = !panel->GetItemMenuState().ThereAreDirs;
  FOR_VECTOR (i, paths)
    if (needExtract && !DoNeedExtract(paths[i]))
      needExtract = false;
  if (needExtract)
  {
    UString folder ('*');
    if (paths.Size() == 1)
    {
      folder = GetSubFolderNameForExtract(fs2us(fi0.Name));
      commands.insert(sub->addAction(UiString(IDS_CONTEXT_OPEN)), [panel]() { panel->OpenSelectedAsArchive(); });
      // upstream's kOpenTypes: what to take it for
      QMenu *types = sub->addMenu(UiString(IDS_CONTEXT_OPEN));
      for (const char *type : { "*", "#", "#:e", "7z", "zip", "cab", "rar" })
        commands.insert(types->addAction(QLatin1String(type)), [panel, type]() {
          panel->OpenSelectedAsArchive(UString(type)); });
    }
    folder.Add_PathSepar();
    add(UiString(IDS_CONTEXT_EXTRACT), "--extract");
    add(UiString(IDS_CONTEXT_EXTRACT_HERE), "--extract-here");
    add(FormatReducedName(IDS_CONTEXT_EXTRACT_TO, folder), "--extract-to");
    add(UiString(IDS_CONTEXT_TEST), "--test");
  }

  UString baseName;
  const UString arcName = CreateArchiveName(paths, false, paths.Size() == 1 ? &fi0 : NULL, baseName);
  add(UiString(IDS_CONTEXT_COMPRESS), "--add");
  add(UiString(IDS_CONTEXT_COMPRESS_EMAIL), "--add-email");
  // not over the item itself
  if (!(arcName + L".7z").IsEqualTo_NoCase(fs2us(fi0.Name)))
  {
    add(FormatReducedName(IDS_CONTEXT_COMPRESS_TO, arcName + L".7z"), "--add-7z");
    add(FormatReducedName(IDS_CONTEXT_COMPRESS_TO_EMAIL, arcName + L".7z"), "--add-7z-email");
  }
  if (!(arcName + L".zip").IsEqualTo_NoCase(fs2us(fi0.Name)))
  {
    add(FormatReducedName(IDS_CONTEXT_COMPRESS_TO, arcName + L".zip"), "--add-zip");
    add(FormatReducedName(IDS_CONTEXT_COMPRESS_TO_EMAIL, arcName + L".zip"), "--add-zip-email");
  }
}

// upstream CFileMenu::Load, but also with no item to work on
static bool IsCommandEnabled(UInt32 id, const Panel::CItemMenuState &st)
{
  switch (id)
  {
    case IDM_OPEN:
      if (st.OnParentItem)
        return true;
      return st.NumItems != 0 && !st.IsHash;
    case IDM_OPEN_INSIDE:
    case IDM_OPEN_INSIDE_ONE:
    case IDM_OPEN_INSIDE_PARSER:
    case IDM_OPEN_OUTSIDE:
    case IDM_FILE_VIEW:
    case IDM_FILE_EDIT:
      return st.NumItems != 0 && !st.IsHash;
    case IDM_COPY_TO:
      return !st.IsHash;
    case IDM_MOVE_TO:
    case IDM_CREATE_FOLDER:
    case IDM_CREATE_FILE:
      return !st.ReadOnly && !st.IsHash;
    case IDM_COMMENT:
      return st.NumItems != 0 && !st.ReadOnly && !st.IsHash;
    case IDM_RENAME:
      return st.NumItems != 0 && !st.ReadOnly;
    case IDM_DELETE:
      return st.NumSelected != 0 && !st.ReadOnly;
    case IDM_LINK:
      return st.NumItems == 1 && st.IsFs;
    case IDM_SPLIT:
    case IDM_COMBINE:
      return st.NumItems == 1 && st.IsFs && !st.ThereAreDirs;
  }
  return true;
}

// with nothing selected, the File menu's commands take the focused item, but
// Delete doesn't
void MainWindow::UpdateFileMenu()
{
  UpdateDiffAction();
  const Panel::CItemMenuState st = GetPanel()->GetItemMenuState(true);
  for (QAction *a : _fileMenu->actions())
    if (a != _diffAction && !a->isSeparator() && !a->menu())
      a->setEnabled(IsCommandEnabled(a->data().toUInt(), st));
}

void MainWindow::ShowItemMenu(unsigned panelIndex, const QPoint &pos)
{
  SetFocusedPanel(panelIndex);
  Panel *panel = _panels[panelIndex];
  const Panel::CItemMenuState st = panel->GetItemMenuState();
  QMenu menu(this);
  // run once the menu is gone, not from inside it
  CMenuCommands commands;
  if (st.IsFs)
    Add7ZipMenu(menu, panel, commands);
  menu.addSeparator();

  // not the File menu's own actions, which are for the focused item if none
  // is selected
  UpdateDiffAction();
  for (QAction *a : _fileMenu->actions())
  {
    if (a == _exitAction || !a->isVisible())
      continue;
    if (a->isSeparator())
      menu.addSeparator();
    else if (a->menu())
      menu.addAction(a);  // CRC
    else
    {
      QString text = a->text();
      if (!a->shortcut().isEmpty())
        text += QLatin1Char('\t') + a->shortcut().toString(QKeySequence::NativeText);
      QAction *item = menu.addAction(text);
      item->setEnabled(a == _diffAction ? a->isEnabled() : IsCommandEnabled(a->data().toUInt(), st));
      if (a->data().toUInt() == IDM_PROPERTIES)
        commands.insert(item, [panel]() { panel->Properties(false); });
      else
        commands.insert(item, [a]() { a->trigger(); });
    }
  }

  const auto command = commands.constFind(menu.exec(pos));
  if (command != commands.constEnd())
    (*command)();
}
