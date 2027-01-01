// MainWindow.h -- 7zFM's main window (upstream App.cpp, MyLoadMenu.cpp).

#ifndef Z7QT_MAIN_WINDOW_H
#define Z7QT_MAIN_WINDOW_H

#include <QHash>
#include <QMainWindow>

#include <functional>

class QAction;
class QSplitter;
class QToolBar;
class Panel;

class MainWindow : public QMainWindow
{
  Q_OBJECT
public:
  MainWindow();
  // the focused panel (upstream CApp::GetFocusedPanel); menus act on it
  Panel *GetPanel() const { return _panels[_lastFocused]; }
  Panel *GetPanel(unsigned i) const { return _panels[i]; }
  unsigned NumPanels() const { return _numPanels; }
  // start path for the focused panel; the other one opens its saved folder
  void OpenStartPaths(const QString &start, const QString &arcFormat = QString());
  void SwitchOnOffOnePanel();             // F9
  void OnCopy(bool move, bool copyToSame); // F5 / F6
  void Options();                          // Tools > Options
  void DeleteTempFiles();
  void FoldersHistory();

protected:
  void closeEvent(QCloseEvent *e) override;
  QMenu *createPopupMenu() override;
  // files dropped beside the panels become an archive
  void dragEnterEvent(QDragEnterEvent *e) override;
  void dropEvent(QDropEvent *e) override;

private:
  bool CanClose();
  void CopyFrom(unsigned srcPanel, bool move, bool copyToSame);
  void CreateMenus();
  void CreateToolBar();
  void FillToolBar();
  void FillToolbarsMenu(QMenu *menu);
  void Retranslate();
  void SyncViewChecks();
  void UpdateTitle(const QString &path);
  void OpenInsideAction(const wchar_t *type);
  bool GetDiffPaths(QStringList &paths) const;
  void DiffFiles();                        // File > Diff
  void UpdateDiffAction();
  void UpdateFileMenu();
  // the items' context menu (ItemMenu.cpp)
  typedef QHash<QAction *, std::function<void()>> CMenuCommands;
  void ShowItemMenu(unsigned panelIndex, const QPoint &pos);
  void Add7ZipMenu(QMenu &menu, Panel *panel, CMenuCommands &commands);
  void UpdateFlatAction();
  void About();
  void RebuildFavoritesMenu();
  void OpenFavorite(const QString &path);
  void SetFavorite(int index);
  void SetFocusedPanel(unsigned index);
  void BindPanelToSavedPath(unsigned index);

  // upstream CApp: two panels, one of them hidden with NumPanels == 1
  Panel *_panels[2];
  bool _panelBound[2] = { false, false };
  unsigned _numPanels = 1;
  unsigned _lastFocused = 0;
  QSplitter *_splitter;
  QMenu *_fileMenu;
  QAction *_diffAction;
  QAction *_exitAction;
  QAction *_flatAction;
  QAction *_twoPanelsAction;
  QAction *_viewActions[4];
  QMenu *_favoritesMenu;
  QToolBar *_toolBar = nullptr;
};

#endif
