// UiLang.h -- a string by ID for Qt widgets: upstream 7-Zip's IDs (from its
// resources, translated by data/lang) or 7zfm-qt's own (src/core/LangIds.h,
// translated by data/lang/7zfm-qt).

#ifndef Z7QT_UI_LANG_H
#define Z7QT_UI_LANG_H

#include "7zip/UI/FileManager/LangUtils.h"

#include "LangIds.h"
#include "QtConv.h"

#include <QString>

inline QString UiString(UInt32 id)
{
  return ToQ(LangString(id));
}

// without the '&' of a mnemonic ("&&" stays one '&'), for tooltips
inline QString UiStringPlain(UInt32 id)
{
  const QString s = UiString(id);
  QString r;
  for (int i = 0; i < s.size(); i++)
  {
    if (s[i] == QLatin1Char('&') && i + 1 < s.size())
      i++;
    r += s[i];
  }
  return r;
}

// Qt's own strings (message box buttons, file dialogs) in the language of
// 7-Zip's language file (g_LangID), from Qt's translations when installed
void LoadQtTranslations();

// with "{0}" filled in, as upstream's MyFormatNew() does
inline QString UiFormat(UInt32 id, const QString &arg0)
{
  return UiString(id).replace(QLatin1String("{0}"), arg0);
}

#endif
