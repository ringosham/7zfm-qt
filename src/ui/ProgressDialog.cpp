// ProgressDialog.cpp

#include "ProgressDialog.h"

#include "Common/Common.h"
#include "Common/IntToString.h"

#include "7zip/UI/FileManager/LangUtils.h"
#include "7zip/UI/FileManager/ProgressDialog2Res.h"

#include "ListFormat.h"
#include "Priority.h"
#include "ProgressSync.h"
#include "QtConv.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QEventLoop>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

static QString L(UInt32 id, const char *fallback)
{
  const UString s = LangString(id);
  QString q = s.IsEmpty() ? QString::fromLatin1(fallback) : ToQ(s);
  q.remove(QLatin1Char('&'));
  if (q.endsWith(QLatin1Char(':')))
    q.chop(1);
  return q;
}

// with its '&', as upstream's buttons
static QString ButtonText(UInt32 id, const char *fallback)
{
  const UString s = LangString(id);
  return s.IsEmpty() ? QString::fromLatin1(fallback) : ToQ(s);
}

static QString SizeStr(UInt64 v)
{
  return ToQ(ConvertSizeToString(v));
}

static QString SizeStrMB(UInt64 v)
{
  // like upstream: "123 MB" for big values, bytes otherwise
  if (v < ((UInt64)1 << 20) * 10)
    return SizeStr(v) + QLatin1String(" B");
  return SizeStr(v >> 20) + QLatin1String(" MB");
}

static QString TimeStr(qint64 sec)
{
  const qint64 h = sec / 3600;
  const qint64 m = (sec / 60) % 60;
  const qint64 s = sec % 60;
  return QString::asprintf("%02lld:%02lld:%02lld", (long long)h, (long long)m, (long long)s);
}

// the path being worked on gets this many lines, so the dialog keeps its
// size; a longer path loses its middle
static const int kPathLines = 3;

// (s) broken into lines of at most (width) pixels: after a '/' or a space
// where there is one, anywhere otherwise (paths often have no spaces)
static QString WrapPath(const QString &in, const QFontMetrics &fm, int width)
{
  QString s = in;
  const int budget = width * kPathLines * 9 / 10;
  if (fm.horizontalAdvance(s) > budget)
    s = fm.elidedText(s, Qt::ElideMiddle, budget);
  QStringList lines;
  QString cur;
  for (int i = 0; i < s.size(); )
  {
    // a character, with its low surrogate
    const int n = (s[i].isHighSurrogate() && i + 1 < s.size()) ? 2 : 1;
    const QString c = s.mid(i, n);
    i += n;
    if (!cur.isEmpty() && fm.horizontalAdvance(cur + c) > width)
    {
      int brk = -1;
      for (int k = cur.size() - 1; k > 0; k--)
        if (cur[k] == QLatin1Char('/') || cur[k] == QLatin1Char(' '))
        {
          brk = k + 1;
          break;
        }
      if (brk > 0 && brk < cur.size())
      {
        lines << cur.left(brk);
        cur = cur.mid(brk);
      }
      else
      {
        lines << cur;
        cur.clear();
      }
    }
    cur += c;
  }
  if (!cur.isEmpty())
    lines << cur;
  while (lines.size() > kPathLines)
  {
    // what the 9/10 budget didn't leave room for: keep both ends
    lines.removeAt(kPathLines / 2);
    lines[kPathLines / 2] = fm.elidedText(QStringLiteral("\u2026") + lines[kPathLines / 2], Qt::ElideRight, width);
  }
  return lines.join(QLatin1Char('\n'));
}

ProgressDialog::ProgressDialog(CProgressSync &sync, const QString &title, QWidget *parent):
    QDialog(parent),
    _sync(sync),
    _title(title)
{
  setWindowTitle(title);
  setModal(true);
  auto *grid = new QGridLayout;
  QLabel *nameLabel = nullptr;  // the last pair's
  auto addPair = [&](int row, int col, const QString &name) {
    auto *n = nameLabel = new QLabel(name + QLatin1Char(':'));
    auto *v = new QLabel;
    v->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    v->setMinimumWidth(110);
    grid->addWidget(n, row, col * 2);
    grid->addWidget(v, row, col * 2 + 1);
    return v;
  };
  _elapsedLabel = addPair(0, 0, L(IDT_PROGRESS_ELAPSED, "Elapsed time"));
  _remainingLabel = addPair(1, 0, L(IDT_PROGRESS_REMAINING, "Remaining time"));
  _filesLabel = addPair(2, 0, L(IDT_PROGRESS_FILES, "Files"));
  _errorsLabel = addPair(4, 0, L(IDT_PROGRESS_ERRORS, "Errors"));
  _errorsName = nameLabel;
  _errorsName->hide();
  _errorsLabel->hide();
  _totalLabel = addPair(0, 1, L(IDT_PROGRESS_TOTAL, "Total size"));
  _speedLabel = addPair(1, 1, L(IDT_PROGRESS_SPEED, "Speed"));
  _processedLabel = addPair(2, 1, L(IDT_PROGRESS_PROCESSED, "Processed"));
  _packedLabel = addPair(3, 1, L(IDT_PROGRESS_PACKED, "Compressed size"));
  QLabel *const packedName = nameLabel;
  _ratioLabel = addPair(4, 1, L(IDT_PROGRESS_RATIO, "Compression ratio"));
  if (!_sync.ShowCompressionInfo)
    for (QLabel *l : { packedName, _packedLabel, nameLabel, _ratioLabel })
      l->hide();
  grid->setColumnMinimumWidth(2, 24);

  _statusLabel = new QLabel;
  _pathLabel = new QLabel;
  _pathLabel->setTextFormat(Qt::PlainText);
  _pathLabel->setMinimumWidth(420);
  // wrapped by WrapPath(), in a fixed number of lines: a label that wraps
  // itself grows as the path does, and the dialog doesn't, so the rows
  // above were squeezed
  _pathLabel->setFixedHeight(_pathLabel->fontMetrics().lineSpacing() * kPathLines
      + _pathLabel->contentsMargins().top() + _pathLabel->contentsMargins().bottom());
  _pathLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  _bar = new QProgressBar;
  _bar->setRange(0, 1000);
  _bar->setTextVisible(true);

  _errors = new QPlainTextEdit;
  _errors->setReadOnly(true);
  _errors->setLineWrapMode(QPlainTextEdit::NoWrap);
  _errors->setMaximumBlockCount(10000);  // the window at the end has all
  _errors->setMinimumHeight(_errors->fontMetrics().lineSpacing() * 6);
  _errors->hide();

  auto *buttons = new QDialogButtonBox;
  _priorityButton = buttons->addButton(QString(), QDialogButtonBox::ActionRole);
  _priorityButton->setText(ButtonText(IDB_PROGRESS_BACKGROUND, "&Background"));
  if (!CanSetBackgroundPriority())
    _priorityButton->hide();
  connect(_priorityButton, &QPushButton::clicked, this, &ProgressDialog::OnPriority);
  _pauseButton = buttons->addButton(ButtonText(IDB_PAUSE, "&Pause"), QDialogButtonBox::ActionRole);
  _cancelButton = buttons->addButton(QDialogButtonBox::Cancel);
  connect(_pauseButton, &QPushButton::clicked, this, &ProgressDialog::OnPause);
  connect(_cancelButton, &QPushButton::clicked, this, &ProgressDialog::reject);

  auto *lay = new QVBoxLayout(this);
  lay->addLayout(grid);
  lay->addWidget(_statusLabel);
  lay->addWidget(_pathLabel);
  lay->addWidget(_bar);
  lay->addWidget(_errors, 1);
  lay->addWidget(buttons);

  _elapsed.start();
  _timer = new QTimer(this);
  connect(_timer, &QTimer::timeout, this, &ProgressDialog::UpdateUi);
  _timer->start(100);
  UpdateUi();
}

ProgressDialog::~ProgressDialog()
{
  if (_background)
    SetBackgroundPriority(false);
}

void ProgressDialog::OnPriority()
{
  _background = !_background;
  SetBackgroundPriority(_background);
  _priorityButton->setText(_background ? ButtonText(IDS_PROGRESS_FOREGROUND, "&Foreground") : ButtonText(IDB_PROGRESS_BACKGROUND, "&Background"));
}

void ProgressDialog::reject()
{
  // Like upstream: Cancel / Esc / closing the window stops the operation
  // after a Yes, and it pauses meanwhile; the dialog goes away when the
  // worker returns.
  if (_question || _sync.Get_Stopped())
    return;
  const bool wasPaused = _sync.Get_Paused();
  if (!wasPaused)
    OnPause();
  {
    QMessageBox box(QMessageBox::Question, _title, L(IDS_PROGRESS_ASK_CANCEL, "Are you sure you want to cancel?"),
        QMessageBox::Yes | QMessageBox::No, this);
    box.setDefaultButton(QMessageBox::No);
    _question = &box;
    const int answer = box.exec();
    _question = nullptr;
    if (answer != QMessageBox::Yes)
    {
      if (!wasPaused)
        OnPause();
      return;
    }
  }
  _sync.Set_Paused(false);
  _sync.Set_Stopped(true);
  _cancelButton->setEnabled(false);
}

void ProgressDialog::OnPause()
{
  const bool paused = !_sync.Get_Paused();
  _sync.Set_Paused(paused);
  if (paused)
    _pauseStart = _elapsed.elapsed();
  else if (_pauseStart >= 0)
  {
    _pausedMs += _elapsed.elapsed() - _pauseStart;
    _pauseStart = -1;
  }
  _pauseButton->setText(paused ? ButtonText(IDS_CONTINUE, "&Continue") : ButtonText(IDB_PAUSE, "&Pause"));
}

void ProgressDialog::UpdateUi()
{
  UInt64 total, completed, totalFiles, curFiles, inSize, outSize;
  bool filesMode;
  UString status, path, titleFile;
  QStringList errors;
  unsigned numErrors;
  {
    NWindows::NSynchronization::CCriticalSectionLock lock(_sync._cs);
    total = _sync._totalBytes;
    completed = _sync._completedBytes;
    totalFiles = _sync._totalFiles;
    curFiles = _sync._curFiles;
    inSize = _sync._inSize;
    outSize = _sync._outSize;
    filesMode = _sync._filesProgressMode;
    status = _sync._status;
    path = _sync._filePath;
    titleFile = _sync._titleFileName;
    numErrors = _sync.Messages.Size();
    for (unsigned i = _numErrors; i < numErrors; i++)
      errors << QString::number(i + 1) + QLatin1String("  ") + ToQ(_sync.Messages[i]);
  }

  qint64 ms = _elapsed.elapsed() - _pausedMs;
  if (_pauseStart >= 0)
    ms -= _elapsed.elapsed() - _pauseStart;
  _elapsedLabel->setText(TimeStr(ms / 1000));

  UInt64 progressTotal = filesMode ? totalFiles : total;
  UInt64 progressCur = filesMode ? curFiles : completed;
  if (progressTotal != PROGRESS_UNDEFINED_VAL && progressTotal != 0)
  {
    const double f = (double)progressCur / (double)progressTotal;
    _bar->setRange(0, 1000);
    _bar->setValue((int)(qBound(0.0, f, 1.0) * 1000));
    if (ms > 1000 && progressCur > 0)
    {
      const double remain = (double)ms * ((double)progressTotal / (double)progressCur - 1) / 1000;
      _remainingLabel->setText(TimeStr((qint64)qMax(0.0, remain)));
    }
  }
  else
  {
    _bar->setRange(0, 0); // busy indicator
    _remainingLabel->clear();
  }

  QString filesText = SizeStr(curFiles);
  if (totalFiles != PROGRESS_UNDEFINED_VAL)
    filesText += QLatin1String(" / ") + SizeStr(totalFiles);
  _filesLabel->setText(filesText);
  _totalLabel->setText(total != PROGRESS_UNDEFINED_VAL ? SizeStrMB(total) : QString());
  const UInt64 packSize = _sync.CompressingMode ? outSize : inSize;
  const UInt64 unpackSize = _sync.CompressingMode ? inSize : outSize;
  if (packSize == PROGRESS_UNDEFINED_VAL && unpackSize == PROGRESS_UNDEFINED_VAL)
    _processedLabel->setText(SizeStrMB(completed));
  else
  {
    _processedLabel->setText(unpackSize != PROGRESS_UNDEFINED_VAL ? SizeStrMB(unpackSize) : QString());
    _packedLabel->setText(packSize != PROGRESS_UNDEFINED_VAL ? SizeStrMB(packSize) : QString());
  }
  if (ms > 0)
    _speedLabel->setText(SizeStr((UInt64)((double)completed * 1000 / (double)ms / (1 << 20))) + QLatin1String(" MB/s"));
  if (packSize != PROGRESS_UNDEFINED_VAL && unpackSize != PROGRESS_UNDEFINED_VAL && unpackSize != 0)
    _ratioLabel->setText(QString::number((qint64)((double)packSize * 100 / (double)unpackSize)) + QLatin1Char('%'));
  if (numErrors != _numErrors)
  {
    if (_numErrors == 0)
    {
      _errorsName->show();
      _errorsLabel->show();
      _errors->show();
    }
    _numErrors = numErrors;
    _errorsLabel->setText(SizeStr(numErrors));
    _errors->appendPlainText(errors.join(QLatin1Char('\n')));
  }
  _statusLabel->setText(ToQ(status));
  {
    const QString p = ToQ(path);
    const int w = qMax(_pathLabel->contentsRect().width(), _pathLabel->minimumWidth());
    if (p != _pathShown || w != _pathWidth)
    {
      _pathShown = p;
      _pathWidth = w;
      _pathLabel->setText(WrapPath(p, _pathLabel->fontMetrics(), w));
    }
  }

  QString t;
  if (progressTotal != PROGRESS_UNDEFINED_VAL && progressTotal != 0 && _bar->maximum() > 0)
    t = QString::number(_bar->value() / 10) + QLatin1String("% ");
  if (_sync.Get_Paused())
    t += L(IDS_PROGRESS_PAUSED, "Paused") + QLatin1Char(' ');
  t += _title;
  if (!titleFile.IsEmpty())
    t += QLatin1Char(' ') + ToQ(titleFile);
  setWindowTitle(t);
}

namespace {

// Swallows user input aimed at anything but the progress dialog (and the
// prompts it raises), so nothing touches the folder objects meanwhile.
class CInputBlocker : public QObject
{
  QWidget *_allowed;
public:
  explicit CInputBlocker(QWidget *allowed): _allowed(allowed) { qApp->installEventFilter(this); }
  ~CInputBlocker() override { qApp->removeEventFilter(this); }
  bool eventFilter(QObject *obj, QEvent *ev) override
  {
    switch (ev->type())
    {
      case QEvent::MouseButtonPress:
      case QEvent::MouseButtonRelease:
      case QEvent::MouseButtonDblClick:
      case QEvent::KeyPress:
      case QEvent::KeyRelease:
      case QEvent::Wheel:
      case QEvent::Shortcut:
      case QEvent::ShortcutOverride:
      case QEvent::Drop:
      {
        QWidget *w = qobject_cast<QWidget *>(obj);
        if (!w)
          return false;
        QWidget *top = w->window();
        if (top == _allowed->window() || (top->isModal() && top != _allowed->parentWidget()))
          return false;
        return true;
      }
      default:
        return false;
    }
  }
};

}

ProgressDialog *ProgressDialog::s_current = nullptr;

bool ProgressDialog::Run(QWidget *parent, CProgressSync &sync, const QString &title,
    const std::function<void()> &work, bool waitMode)
{
  ProgressDialog dlg(sync, title, parent ? parent->window() : nullptr);
  ProgressDialog *const previous = s_current;
  s_current = &dlg;
  {
    CInputBlocker blocker(&dlg);
    QApplication::setOverrideCursor(Qt::BusyCursor);
    QThread *thread = QThread::create(work);
    QEventLoop loop;
    QObject::connect(thread, &QThread::finished, &loop, &QEventLoop::quit);
    // it was past the last point where it pauses: nothing is left to cancel
    QObject::connect(thread, &QThread::finished, &dlg, [&dlg]() {
      if (dlg._question)
        dlg._question->done(QMessageBox::No);
    });
    QTimer showTimer;
    showTimer.setSingleShot(true);
    QObject::connect(&showTimer, &QTimer::timeout, &dlg, [&]() {
      if (thread->isFinished())
        return;
      // a prompt from the worker (password, overwrite...) is open: don't
      // cover it with the progress window; try again later
      QWidget *modal = QApplication::activeModalWidget();
      if (modal && modal != &dlg && !dlg.isVisible())
      {
        showTimer.start(200);
        return;
      }
      QApplication::restoreOverrideCursor();
      dlg.show();
    });
    thread->start();
    showTimer.start(waitMode ? 500 : 0);
    // never return while the worker runs (e.g. if the application is asked
    // to quit meanwhile): an archive update must not be cut off
    while (!thread->isFinished())
    {
      loop.exec();
      // after a request to quit, exec() returns at once
      if (!thread->wait(20))
        QCoreApplication::processEvents();
    }
    thread->wait();
    delete thread;
    if (!dlg.isVisible())
      QApplication::restoreOverrideCursor();
    // Windows activates the owner when the progress window goes away; Qt
    // leaves no active window (keys and shortcuts are lost), so do it here
    const bool wasActive = dlg.isActiveWindow();
    dlg.hide();
    if (wasActive && dlg.parentWidget())
      dlg.parentWidget()->activateWindow();
  }
  s_current = previous;

  QStringList messages;
  QString okMessage, okTitle;
  {
    NWindows::NSynchronization::CCriticalSectionLock lock(sync._cs);
    FOR_VECTOR (i, sync.Messages)
      messages << ToQ(sync.Messages[i]);
    if (!sync.FinalMessage.ErrorMessage.Message.IsEmpty())
      messages << ToQ(sync.FinalMessage.ErrorMessage.Message);
    okMessage = ToQ(sync.FinalMessage.OkMessage.Message);
    okTitle = ToQ(sync.FinalMessage.OkMessage.Title);
  }
  if (!messages.isEmpty())
    ShowMessagesDialog(parent, title, messages);
  else if (!okMessage.isEmpty())
    QMessageBox::information(parent ? parent->window() : nullptr, okTitle.isEmpty() ? title : okTitle, okMessage);
  else
    return false;
  return true;
}

void ShowMessagesDialog(QWidget *parent, const QString &title, const QStringList &messages)
{
  QDialog d(parent ? parent->window() : nullptr);
  d.setWindowTitle(title);
  auto *text = new QPlainTextEdit;
  text->setReadOnly(true);
  text->setPlainText(messages.join(QLatin1String("\n\n")));
  text->setMinimumSize(520, 220);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
  auto *lay = new QVBoxLayout(&d);
  lay->addWidget(text);
  lay->addWidget(buttons);
  d.exec();
}
