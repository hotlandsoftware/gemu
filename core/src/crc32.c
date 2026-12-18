/* crc32.c - gemu/crc32.h, on core/third_party/lzma/7zCrc.c. */
#include "gemu/crc32.h"
#include "../third_party/lzma/7zCrc.h"

uint32_t gemu_crc32(uint32_t crc, const void *data, size_t len) {
    /* Writes the same table every time, so a race to build it is harmless. */
    static volatile int ready;
    if (!ready) { CrcGenerateTable(); ready = 1; }
    return CRC_GET_DIGEST(CrcUpdate(crc ^ CRC_INIT_VAL, data, len));
}
