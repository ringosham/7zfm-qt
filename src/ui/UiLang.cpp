// UiLang.cpp -- Qt's own strings (message box buttons, file dialogs, text
// field menus) in the language 7-Zip's language file is in (see UiLang.h).

#include "UiLang.h"

#include <QCoreApplication>
#include <QLibraryInfo>
#include <QLocale>
#include <QTranslator>

static QTranslator *g_QtTranslator = nullptr;

void LoadQtTranslations()
{
  if (g_QtTranslator)
  {
    QCoreApplication::removeTranslator(g_QtTranslator);
    delete g_QtTranslator;
    g_QtTranslator = nullptr;
  }
  // the language file's name ("de", "zh-tw", "pt-br.txt"); "-" or none is
  // English, which Qt is already in
  QString id = ToQ(g_LangID).toLower();
  if (id.endsWith(QLatin1String(".txt")))
    id.chop(4);
  if (id.isEmpty() || id == QLatin1String("-") || id == QLatin1String("en"))
    return;
  // upstream's names that aren't a locale name
  static const char * const kNames[][2] =
  {
    { "zh-tw", "zh_TW" }, { "zh-cn", "zh_CN" }, { "pt-br", "pt_BR" },
    { "sr-spl", "sr_Latn" }, { "sr-spc", "sr" }, { "uz-cyrl", "uz_Cyrl" },
    { "pa-in", "pa" }, { "ku-ckb", "ckb" }, { "va", "ca" },
    { "mng", "mn" }, { "mng2", "mn" }
  };
  QString name = id;
  for (const auto &n : kNames)
    if (id == QLatin1String(n[0]))
      name = QLatin1String(n[1]);
  auto *t = new QTranslator;
  if (t->load(QLocale(name), QStringLiteral("qtbase"), QStringLiteral("_"),
      QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
  {
    QCoreApplication::installTranslator(t);
    g_QtTranslator = t;
  }
  else
    delete t;
}
