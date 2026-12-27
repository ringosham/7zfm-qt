// Crc32c.h -- 7zfm-qt: CRC-32C (Castagnoli), which file systems check their
// metadata with. By the processor's instruction where there is one.

#ifndef Z7QT_CRC32C_H
#define Z7QT_CRC32C_H

#include "Common/MyTypes.h"

#include <stddef.h>

namespace NArchive {
namespace NItemArc {

UInt32 Crc32c(const Byte *p, size_t size);

}}

#endif
