// Crc32c.cpp -- 7zfm-qt: see Crc32c.h.

#include "Crc32c.h"

#include "ItemArchive.h"

#include <string.h>

namespace NArchive {
namespace NItemArc {

struct CCrc32cTable
{
  UInt32 T[8][256];
  CCrc32cTable()
  {
    for (unsigned i = 0; i < 256; i++)
    {
      UInt32 r = i;
      for (unsigned k = 0; k < 8; k++)
        r = (r >> 1) ^ (0x82F63B78 & ((UInt32)0 - (r & 1)));
      T[0][i] = r;
    }
    for (unsigned i = 0; i < 256; i++)
      for (unsigned k = 1; k < 8; k++)
        T[k][i] = (T[k - 1][i] >> 8) ^ T[0][T[k - 1][i] & 0xFF];
  }
};

static UInt32 Crc32c_Table(UInt32 crc, const Byte *p, size_t size)
{
  static const CCrc32cTable t;
  for (; size >= 8; size -= 8, p += 8)
  {
    const UInt32 a = crc ^ GetUi32(p);
    const UInt32 b = GetUi32(p + 4);
    crc = t.T[7][a & 0xFF] ^ t.T[6][(a >> 8) & 0xFF] ^ t.T[5][(a >> 16) & 0xFF] ^ t.T[4][a >> 24]
        ^ t.T[3][b & 0xFF] ^ t.T[2][(b >> 8) & 0xFF] ^ t.T[1][(b >> 16) & 0xFF] ^ t.T[0][b >> 24];
  }
  for (; size != 0; size--)
    crc = t.T[0][(crc ^ *p++) & 0xFF] ^ (crc >> 8);
  return crc;
}

#if defined(__x86_64__) && defined(__GNUC__)
__attribute__((target("sse4.2")))
static UInt32 Crc32c_Hw(UInt32 crc, const Byte *p, size_t size)
{
  UInt64 c = crc;
  for (; size >= 8; size -= 8, p += 8)
  {
    UInt64 v;
    memcpy(&v, p, 8);
    c = __builtin_ia32_crc32di(c, v);
  }
  crc = (UInt32)c;
  for (; size != 0; size--)
    crc = __builtin_ia32_crc32qi(crc, *p++);
  return crc;
}
#endif

UInt32 Crc32c(const Byte *p, size_t size)
{
#if defined(__x86_64__) && defined(__GNUC__)
  static const bool hw = __builtin_cpu_supports("sse4.2");
  if (hw)
    return ~Crc32c_Hw(0xFFFFFFFF, p, size);
#endif
  return ~Crc32c_Table(0xFFFFFFFF, p, size);
}

}}
