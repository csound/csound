#define __BUILDING_LIBCSOUND
#include "csoundCore.h"
#include <stdint.h>
#include <string.h>

uint64_t pfield_string_code_bits_c(int32_t index)
{
    cs_float code = csound_encode_sstrcod(index);
    uint64_t bits = 0;
    memcpy(&bits, &code, sizeof(code));
    return bits;
}
