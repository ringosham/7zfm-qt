// codec.cpp -- in the 7-Zip library for the tests: the method "XorTest",
// which changes each byte, so that data made with it can't be read without it,
// and the checksum "SumTest".

#include "Common/MyCom.h"
#include "7zip/ICoder.h"
#include "7zip/Common/RegisterCodec.h"
#include "7zip/Common/StreamUtils.h"

namespace {

Z7_CLASS_IMP_NOQIB_1(CXorCoder, ICompressCoder)
};

Z7_COM7F_IMF(CXorCoder::Code(ISequentialInStream *inStream, ISequentialOutStream *outStream,
    const UInt64 *, const UInt64 *outSize, ICompressProgressInfo *progress))
{
  static const UInt32 kSize = 1 << 16;
  Byte buf[kSize];
  for (UInt64 pos = 0;;)
  {
    UInt32 size = kSize;
    if (outSize && size > *outSize - pos)
      size = (UInt32)(*outSize - pos);
    if (size == 0)
      return S_OK;
    RINOK(inStream->Read(buf, size, &size))
    if (size == 0)
      return S_OK;
    for (UInt32 i = 0; i < size; i++)
      buf[i] ^= 0x5A;
    RINOK(WriteStream(outStream, buf, size))
    pos += size;
    if (progress)
      RINOK(progress->SetRatioInfo(&pos, &pos))
  }
}

REGISTER_CODEC_CREATE(CreateCodec, CXorCoder())
REGISTER_CODEC_2(XorTest, CreateCodec, CreateCodec, 0x3F7E5701, "XorTest")

Z7_CLASS_IMP_COM_1(CSumHasher, IHasher)
  UInt32 _sum = 0;
public:
  Byte _pad[16];
};

Z7_COM7F_IMF2(void, CSumHasher::Init()) { _sum = 0; }
Z7_COM7F_IMF2(void, CSumHasher::Update(const void *data, UInt32 size))
{
  for (UInt32 i = 0; i < size; i++)
    _sum += ((const Byte *)data)[i];
}
Z7_COM7F_IMF2(void, CSumHasher::Final(Byte *digest))
{
  for (unsigned i = 0; i < 4; i++)
    digest[i] = (Byte)(_sum >> (8 * i));
}

REGISTER_HASHER(CSumHasher, 0x3F7E5702, "SumTest", 4)

}
