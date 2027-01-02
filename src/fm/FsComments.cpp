// FsComments.cpp

#include "FsComments.h"

#include "Common/StringConvert.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

using std::string;

namespace NFsFolder {

static const char * const kFileName = "descript.ion";
static const char * const kBom = "\xEF\xBB\xBF";
static const off_t kSizeMax = 1 << 26;
static const char kExtra = 4;  // what follows it in a comment is for programs

static HRESULT LastError()
{
  return errno ? HRESULT_FROM_WIN32((DWORD)errno) : E_FAIL;
}

// S_FALSE: there is no such file
static HRESULT ReadAll(const char *path, string &data, struct stat &st)
{
  data.clear();
  // (O_NONBLOCK: it could be a pipe)
  const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0)
    return errno == ENOENT ? S_FALSE : LastError();
  HRESULT res = S_OK;
  if (fstat(fd, &st) != 0)
    res = LastError();
  else if (!S_ISREG(st.st_mode) || st.st_size > kSizeMax)
    res = E_NOTIMPL;
  while (res == S_OK)
  {
    char buf[1 << 14];
    const ssize_t n = read(fd, buf, sizeof(buf));
    if (n == 0)
      break;
    if (n > 0)
      data.append(buf, (size_t)n);
    else if (errno != EINTR)
      res = LastError();
  }
  close(fd);
  // not UTF-16
  if (res == S_OK && data.find('\0') != string::npos)
    res = E_NOTIMPL;
  return res;
}

static bool IsSpace(char c) { return c == ' ' || c == '\t'; }

// upstream GetIDString() / GetValueString(): name comment, "a name" comment
static bool ParseLine(const string &line, string &name, string &comment)
{
  name.clear();
  size_t i = 0, end = line.size();
  while (end != 0 && (line[end - 1] == '\n' || line[end - 1] == '\r'))
    end--;
  while (i < end && IsSpace(line[i]))
    i++;
  for (bool quotes = false; i < end; i++)
  {
    const char c = line[i];
    if (c == '"')
    {
      if (quotes)
      {
        i++;
        break;
      }
      quotes = true;
    }
    else if (IsSpace(c) && !quotes)
      break;
    else
      name += c;
  }
  while (i < end && IsSpace(line[i]))
    i++;
  while (i < end && IsSpace(line[end - 1]))
    end--;
  comment = line.substr(i, end - i);
  comment.resize(comment.find(kExtra) == string::npos ? comment.size() : comment.find(kExtra));
  return !name.empty();
}

// calls func(line with its line end) for each
template <class F> static void ForLines(const string &data, F func)
{
  size_t pos = data.compare(0, 3, kBom) == 0 ? 3 : 0;
  while (pos < data.size())
  {
    size_t next = data.find('\n', pos);
    next = next == string::npos ? data.size() : next + 1;
    func(data.substr(pos, next - pos));
    pos = next;
  }
}

static bool IsAscii(const string &s)
{
  for (const char c : s)
    if ((unsigned char)c >= 0x80)
      return false;
  return true;
}

void CComments::Load(const FString &dirPrefix)
{
  Clear();
  string data, name, comment;
  struct stat st;
  if (ReadAll(dirPrefix + kFileName, data, st) != S_OK)
    return;
  ForLines(data, [&](const string &line) {
    if (ParseLine(line, name, comment))
      _map.emplace(name, comment);  // the first one counts
  });
}

bool CComments::Get(const FString &name, UString &comment) const
{
  if (_map.empty())
    return false;
  const auto it = _map.find(name.Ptr());
  if (it == _map.end() || it->second.empty())
    return false;
  comment = fs2us(FString(it->second.c_str()));
  return true;
}

// a new file next to it that then takes its place, so that a full disk
// doesn't cost the comments
static HRESULT WriteAll(const string &path, const string &data, const struct stat *old)
{
  string temp;
  int fd = -1;
  for (unsigned i = 0; fd < 0 && i < 100; i++)
  {
    temp = path + "." + std::to_string(getpid()) + "-" + std::to_string(i) + ".tmp";
    // the old file's owner and mode follow below; until then nobody else can
    // read what may be private
    fd = open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, old ? 0600 : 0666);
    if (fd < 0 && errno != EEXIST)
      return LastError();
  }
  if (fd < 0)
    return LastError();
  HRESULT res = S_OK;
  for (size_t pos = 0; res == S_OK && pos < data.size();)
  {
    const ssize_t n = write(fd, data.data() + pos, data.size() - pos);
    if (n >= 0)
      pos += (size_t)n;
    else if (errno != EINTR)
      res = LastError();
  }
  if (old)
  {
    // (some file systems have neither)
    if (fchown(fd, old->st_uid, old->st_gid) != 0) {}
    if (fchmod(fd, old->st_mode & 07777) != 0) {}
  }
  if (res == S_OK && fsync(fd) != 0 && errno != EINVAL && errno != ENOTSUP)
    res = LastError();
  if (close(fd) != 0 && res == S_OK)
    res = LastError();
  if (res == S_OK && rename(temp.c_str(), path.c_str()) != 0)
    res = LastError();
  if (res != S_OK)
    unlink(temp.c_str());
  return res;
}

HRESULT CComments::Set(const FString &dirPrefix, const FString &name, const UString &comment)
{
  const string id = name.Ptr();
  // the format has no way to write these
  if (id.find_first_of("\"\r\n") != string::npos)
    return E_NOTIMPL;
  string value;
  {
    UString s = comment;
    s.Replace(L"\r\n", L" ");
    s.Replace(L'\n', L' ');
    s.Replace(L'\r', L' ');
    const int extra = s.Find((wchar_t)kExtra);
    if (extra >= 0)
      s.DeleteFrom((unsigned)extra);
    s.Trim();
    value = us2fs(s).Ptr();
  }

  string path = string(dirPrefix.Ptr()) + kFileName;
  string data;
  struct stat st;
  const HRESULT res = ReadAll(path.c_str(), data, st);
  const bool isNew = (res == S_FALSE);
  if (FAILED(res))
    return res;
  {
    // a link stays one
    struct stat link;
    if (lstat(path.c_str(), &link) == 0)
    {
      char *real = realpath(path.c_str(), NULL);
      if (!real)
        return LastError();
      path = real;
      free(real);
      if (access(path.c_str(), W_OK) != 0)
        return LastError();
    }
  }

  const string eol = data.find('\n') != string::npos && data.find("\r\n") == string::npos ? "\n" : "\r\n";
  const string newLine = value.empty() ? string()
      : (id.find_first_of(" \t") == string::npos ? id : '"' + id + '"') + ' ' + value + eol;
  string out, lineName, lineComment;
  bool found = false, same = false, isUsed = false;
  ForLines(data, [&](const string &line) {
    const bool isPair = ParseLine(line, lineName, lineComment);
    if (!isPair || lineName != id)
    {
      out += line;
      isUsed |= isPair;
      return;
    }
    if (!found)
    {
      same = !value.empty() && lineComment == value;
      out += newLine;
    }
    found = true;
  });
  if (same || (!found && value.empty()))
    return S_OK;
  if (!found)
  {
    if (!out.empty() && out.back() != '\n')
      out += eol;
    out += newLine;
  }
  if (value.empty() && !isUsed)
    return unlink(path.c_str()) == 0 ? S_OK : LastError();

  // as upstream, a mark that it is UTF-8, if the file was nothing else before
  if (data.compare(0, 3, kBom) == 0)
    out.insert(0, kBom);
  else if (IsAscii(data) && !IsAscii(out))
    out.insert(0, string(kBom) + "\r\n");
  return WriteAll(path, out, isNew ? NULL : &st);
}

}
