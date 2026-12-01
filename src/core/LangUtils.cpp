// LangUtils.cpp -- 7zfm-qt changes: the Lang folder is found the Linux way
// (GetLangDirPrefix), and the default language comes from the desktop's
// languages (QLocale) instead of Windows' LANGIDs (OpenDefaultLang,
// Lang_GetShortNames_for_DefaultLang). 7zfm-qt's own strings (IDs from
// IDS_Z7QT_FIRST, src/core/LangIds.h) come from 7zfm-qt/<language>.txt in
// the same folder (g_LangOwn). The functions that set dialog text are in
// src/w32ui/LangDlg.cpp.

#include "compat/Win32Compat.h"

#include "Common/Common.h"

#include "Common/Lang.h"
#include "Common/StringConvert.h"

#include "Windows/FileFind.h"
#include "Windows/Synchronization.h"

#include "7zip/UI/FileManager/LangUtils.h"
#include "7zip/UI/FileManager/RegistryUtils.h"

#include "LangIds.h"

#include <QCoreApplication>
#include <QDir>
#include <QLocale>
#include <QStringList>

using namespace NWindows;

// 7zfm-qt: no g_IsNT (Windows 9x) check before OpenDefaultLang()

UString g_LangID;

// static
CLang g_Lang;
// 7zfm-qt: its own strings, from 7zfm-qt/<language>.txt
static CLang g_LangOwn;
static bool g_Loaded = false;
static NSynchronization::CCriticalSection g_CriticalSection;

bool LangOpen(CLang &lang, CFSTR fileName);
bool LangOpen(CLang &lang, CFSTR fileName)
{
  return lang.Open(fileName, "7-Zip");
}

// 7zfm-qt: Z7QT_LANG_DIR, else share/7zfm-qt/lang beside the program's bin
// folder, else where it is installed, else the source tree (a build that
// isn't installed)
FString GetLangDirPrefix()
{
  QStringList dirs;
  const QByteArray env = qgetenv("Z7QT_LANG_DIR");
  if (!env.isEmpty())
    dirs << QString::fromLocal8Bit(env);
  else
  {
    dirs << QCoreApplication::applicationDirPath() + QStringLiteral("/../share/7zfm-qt/lang");
   #ifdef Z7QT_LANG_INSTALL_DIR
    dirs << QStringLiteral(Z7QT_LANG_INSTALL_DIR);
   #endif
   #ifdef Z7QT_LANG_SOURCE_DIR
    dirs << QStringLiteral(Z7QT_LANG_SOURCE_DIR);
   #endif
  }
  for (const QString &d : dirs)
    if (QDir(d).exists() || &d == &dirs.last())
    {
      const QByteArray path = QDir::cleanPath(d).toLocal8Bit() + '/';
      return FString(path.constData());
    }
  return FString();
}

#ifdef Z7_LANG

void LoadLangOneTime()
{
  NSynchronization::CCriticalSectionLock lock(g_CriticalSection);
  if (g_Loaded)
    return;
  g_Loaded = true;
  ReloadLang();
}

// 7zfm-qt: LangSetDlgItemText, LangSetDlgItems(_Colon, _RemoveColon) and
// LangSetWindowText set dialog text through window handles, which only the
// Q32 layer has: they are in src/w32ui/LangDlg.cpp

// 7zfm-qt: IDs from IDS_Z7QT_FIRST are 7zfm-qt's own
static const wchar_t *LangGet(UInt32 langID)
{
  return langID >= IDS_Z7QT_FIRST ? g_LangOwn.Get(langID) : g_Lang.Get(langID);
}

UString LangString(UInt32 langID)
{
  const wchar_t *s = LangGet(langID);
  if (s)
    return s;
  return MyLoadString(langID);
}

void AddLangString(UString &s, UInt32 langID)
{
  s += LangString(langID);
}

void LangString(UInt32 langID, UString &dest)
{
  const wchar_t *s = LangGet(langID);
  if (s)
  {
    dest = s;
    return;
  }
  MyLoadString(langID, dest);
}

void LangString_OnlyFromLangFile(UInt32 langID, UString &dest)
{
  dest.Empty();
  const wchar_t *s = LangGet(langID);
  if (s)
    dest = s;
}

#if 0 // 7zfm-qt: Windows' LANGIDs; see Lang_GetShortNames_for_DefaultLang
static const char * const kLangs =
  "ar.bg.ca.zh.-tw.-cn.cs.da.de.el.en.es.fi.fr.he.hu.is."
  "it.ja.ko.nl.no.=nb.=nn.pl.pt.-br.rm.ro.ru.sr.=hr.-spl.-spc.=hr.=bs.sk.sq.sv.th.tr."
  "ur.id.uk.be.sl.et.lv.lt.tg.fa.vi.hy.az.eu.hsb.mk."
  "st.ts.tn.ve.xh.zu.af.ka.fo.hi.mt.se.ga.yi.ms.kk."
  "ky.sw.tk.uz.-latn.-cyrl.tt.bn.pa.-in.gu.or.ta.te.kn.ml.as.mr.sa."
  "mn.=mn.=mng.bo.cy.kh.lo.my.gl.kok..sd.syr.si..iu.am.tzm."
  "ks.ne.fy.ps.tl.dv..ff.ha..yo.qu.st.ba.lb.kl."
  "ig.kr.om.ti.gn..la.so.ii..arn..moh..br.."
  "ug.mi.oc.co."
  // "gsw.sah.qut.rw.wo....prs...."
  // ".gd."
  ;

static void FindShortNames(UInt32 primeLang, AStringVector &names)
{
  UInt32 index = 0;
  for (const char *p = kLangs; *p != 0;)
  {
    const char *p2 = p;
    for (; *p2 != '.'; p2++);
    bool isSub = (p[0] == '-' || p[0] == '=');
    if (!isSub)
      index++;
    if (index >= primeLang)
    {
      if (index > primeLang)
        break;
      AString s;
      if (isSub)
      {
        if (p[0] == '-')
          s = names[0];
        else
          p++;
      }
      while (p != p2)
        s.Add_Char((char)(Byte)*p++);
      names.Add(s);
    }
    p = p2 + 1;
  }
}

/*
#include "../../../Common/IntToString.h"

static struct CC1Lang
{
  CC1Lang()
  {
    for (int i = 1; i < 150; i++)
    {
      UString s;
      char ttt[32];
      ConvertUInt32ToHex(i, ttt);
      s += ttt;
      UStringVector names;
      FindShortNames(i, names);

      FOR_VECTOR (k, names)
      {
        s.Add_Space();
        s += names[k];
      }
      OutputDebugStringW(s);
    }
  }
} g_cc1;
*/

// typedef LANGID (WINAPI *GetUserDefaultUILanguageP)();

#endif

// 7zfm-qt: a desktop language (BCP 47, "zh-Hant-TW", "pt-BR", "sr-Latn")
// as upstream's file names: the specific one first ("zh-tw", "pt-br",
// "sr-spl"), then the plain language ("pt"). English has none: it is the
// built-in table.
static void ShortNamesOf(const QString &tag, AStringVector &names)
{
  names.Clear();
  const QStringList parts = tag.toLower().replace(QLatin1Char('_'), QLatin1Char('-')).split(QLatin1Char('-'));
  const QString lang = parts.value(0);
  QString script, region;
  for (int i = 1; i < parts.size(); i++)
  {
    if (parts[i].size() == 4)
      script = parts[i];
    else if (parts[i].size() == 2 || parts[i].size() == 3)
      region = parts[i];
  }
  QString specific;
  QString plain = lang;
  if (lang == QLatin1String("zh"))
  {
    const bool trad = script == QLatin1String("hant") || (script.isEmpty()
        && (region == QLatin1String("tw") || region == QLatin1String("hk") || region == QLatin1String("mo")));
    plain = trad ? QStringLiteral("zh-tw") : QStringLiteral("zh-cn");
  }
  else if (lang == QLatin1String("pt") && region == QLatin1String("br"))
    specific = QStringLiteral("pt-br");
  else if (lang == QLatin1String("sr"))
    plain = script == QLatin1String("latn") ? QStringLiteral("sr-spl") : QStringLiteral("sr-spc");
  else if (lang == QLatin1String("uz") && script == QLatin1String("cyrl"))
    specific = QStringLiteral("uz-cyrl");
  else if (lang == QLatin1String("pa"))
    plain = QStringLiteral("pa-in");
  else if (lang == QLatin1String("ckb"))
    plain = QStringLiteral("ku-ckb");
  else if (lang == QLatin1String("no") || lang == QLatin1String("nb"))
    plain = QStringLiteral("nb");
  if (!specific.isEmpty())
    names.Add(AString(specific.toLatin1().constData()));
  if (!plain.isEmpty())
    names.Add(AString(plain.toLatin1().constData()));
}

// as upstream's: names[subLang] is the language's own file, names[0] the
// one to fall back to
void Lang_GetShortNames_for_DefaultLang(AStringVector &names, unsigned &subLang)
{
  names.Clear();
  subLang = 0;
  const QStringList langs = QLocale::system().uiLanguages();
  if (langs.isEmpty())
    return;
  AStringVector found;
  ShortNamesOf(langs.first(), found);
  // upstream's order: the plain language first, the specific one at subLang
  for (unsigned i = found.Size(); i-- > 0;)
    names.Add(found[i]);
  subLang = names.Size() > 1 ? 1 : 0;
}

// 7zfm-qt: 7zfm-qt's own strings for the language file just opened
static void OpenOwnLang(const FString &langPath)
{
  const int slash = langPath.ReverseFind_PathSepar();
  FString path (GetLangDirPrefix());
  path += "7zfm-qt" STRING_PATH_SEPARATOR;
  path += langPath.Ptr((unsigned)(slash + 1));
  LangOpen(g_LangOwn, path);
}

// the desktop's languages in their order, up to English, which has no file
static void OpenDefaultLang()
{
  const FString dirPrefix (GetLangDirPrefix());
  const QStringList langs = QLocale::system().uiLanguages();
  for (const QString &tag : langs)
  {
    if (tag.startsWith(QLatin1String("en"), Qt::CaseInsensitive)
        && (tag.size() == 2 || tag[2] == QLatin1Char('-') || tag[2] == QLatin1Char('_')))
      return;
    AStringVector names;
    ShortNamesOf(tag, names);
    FOR_VECTOR (i, names)
    {
      FString path (dirPrefix);
      path += names[i];
      path += ".txt";
      if (LangOpen(g_Lang, path))
      {
        g_LangID = names[i];
        OpenOwnLang(path);
        return;
      }
    }
  }
}

void ReloadLang()
{
  g_Lang.Clear();
  g_LangOwn.Clear(); // 7zfm-qt
  ReadRegLang(g_LangID);
  if (g_LangID.IsEmpty())
  {
    OpenDefaultLang();
    return;
  }
  if (g_LangID.Len() > 1 || g_LangID[0] != L'-')
  {
    FString s = us2fs(g_LangID);
    if (s.ReverseFind_PathSepar() < 0)
    {
      if (s.ReverseFind_Dot() < 0)
        s += ".txt";
      s.Insert(0, GetLangDirPrefix());
      if (LangOpen(g_Lang, s))
        OpenOwnLang(s); // 7zfm-qt
    }
  }
}

#endif
