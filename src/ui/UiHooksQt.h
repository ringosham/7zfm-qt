// UiHooksQt.h -- IUiHooks implemented with Qt widgets.

#ifndef Z7QT_UI_HOOKS_QT_H
#define Z7QT_UI_HOOKS_QT_H

#include "UiHooks.h"

#include <QPointer>
#include <QWidget>

#include <functional>

class UiHooksQt : public IUiHooks
{
  QPointer<QWidget> _parent;
public:
  explicit UiHooksQt(QWidget *parent): _parent(parent) {}

  bool RunWithProgress(CProgressSync &sync, const UString &title,
      const std::function<void()> &work, bool waitMode) override;
  bool AskPassword(UString &password) override;
  void ShowError(const UString &message) override;
  EOverwriteAnswer AskOverwrite(const COverwriteFileInfo &oldFile, const COverwriteFileInfo &newFile) override;
  bool AskMemoryUse(CMemUseQuestion &q) override;
  bool AskFreeSpace(const UString &path, UInt64 size, UInt64 free) override;
  bool RunExtractDialog(CExtractDialog &dialog) override;
  void ShowPropertyList(const UString &title, const UStringVector &names, const UStringVector &values) override;
  bool FindNetworkPlaces(const UString &url, CObjectVector<CNetworkPlace> &places) override;

  QWidget *DialogParent() const;
};

// Runs (f) on the GUI thread and waits for it (direct call if already there).
void RunOnGuiThread(const std::function<void()> &f);

#endif
