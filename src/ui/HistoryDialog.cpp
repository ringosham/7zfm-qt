// HistoryDialog.cpp -- see HistoryDialog.h

#include "HistoryDialog.h"

#include "UiLang.h"

#include "7zip/UI/FileManager/resource.h"

#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QGuiApplication>
#include <QHeaderView>
#include <QPushButton>
#include <QShortcut>
#include <QTreeWidget>
#include <QVBoxLayout>

// an item's path: the root folder's is empty, and its text is a name
static QString PathOf(const QTreeWidgetItem *item)
{
  return item->data(0, Qt::UserRole).toString();
}

bool ShowHistoryDialog(QWidget *parent, QStringList &folders, QString &folder)
{
  QDialog d(parent);
  d.setWindowTitle(UiString(IDS_FOLDERS_HISTORY));
  auto *list = new QTreeWidget;
  list->setHeaderHidden(true);
  list->setRootIsDecorated(false);
  list->setUniformRowHeights(true);
  list->setSelectionMode(QAbstractItemView::ExtendedSelection);
  // a long path scrolls
  list->header()->setStretchLastSection(false);
  list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
  for (const QString &f : folders)
    (new QTreeWidgetItem(list, { f.isEmpty() ? UiString(IDS_COMPUTER) : f }))->setData(0, Qt::UserRole, f);
  list->setCurrentItem(list->topLevelItem(0));

  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Close);
  QPushButton *remove = buttons->addButton(UiString(IDS_BUTTON_DELETE), QDialogButtonBox::ActionRole);
  const auto update = [=]() {
    buttons->button(QDialogButtonBox::Ok)->setEnabled(list->selectedItems().size() == 1);
    remove->setEnabled(!list->selectedItems().isEmpty());
  };
  const auto removeSelected = [list]() {
    int row = 0;
    for (int i = list->topLevelItemCount() - 1; i >= 0; i--)
      if (list->topLevelItem(i)->isSelected())
      {
        delete list->takeTopLevelItem(i);
        row = i;
      }
    // the next one, as upstream: another Delete takes that
    if (QTreeWidgetItem *next = list->topLevelItem(qMin(row, list->topLevelItemCount() - 1)))
      list->setCurrentItem(next);
    list->setFocus();
  };
  const auto copy = [list]() {
    QStringList l;
    for (int i = 0; i < list->topLevelItemCount(); i++)
      if (list->topLevelItem(i)->isSelected())
        l << list->topLevelItem(i)->text(0);
    if (!l.isEmpty())
      QGuiApplication::clipboard()->setText(l.join(QLatin1Char('\n')));
  };
  QObject::connect(list, &QTreeWidget::itemSelectionChanged, &d, update);
  QObject::connect(list, &QTreeWidget::itemDoubleClicked, &d, &QDialog::accept);
  QObject::connect(remove, &QPushButton::clicked, &d, removeSelected);
  QObject::connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
  QObject::connect(new QShortcut(QKeySequence(Qt::Key_Delete), list), &QShortcut::activated, &d, removeSelected);
  // (the view's own Ctrl+C takes only the current item)
  for (const int key : { (int)Qt::Key_C, (int)Qt::Key_Insert })
    QObject::connect(new QShortcut(QKeySequence(Qt::CTRL | (Qt::Key)key), list), &QShortcut::activated, &d, copy);
  update();

  auto *lay = new QVBoxLayout(&d);
  lay->addWidget(list);
  lay->addWidget(buttons);
  d.resize(640, 420);
  list->setFocus();
  const bool open = d.exec() == QDialog::Accepted;

  folders.clear();
  for (int i = 0; i < list->topLevelItemCount(); i++)
    folders << PathOf(list->topLevelItem(i));
  const QList<QTreeWidgetItem *> selected = list->selectedItems();
  if (!open || selected.size() != 1)
    return false;
  folder = PathOf(selected[0]);
  return true;
}
