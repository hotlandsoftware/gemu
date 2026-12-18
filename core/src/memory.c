#include "gemu/memory.h"
#include "gemu/util.h"
#include <stdlib.h>
#include <string.h>

bool gemu_mem_load_file(GemuMemory *m, uint32_t addr, const char *path, size_t *out_len) {
    size_t len;
    uint8_t *data = gemu_read_file(path, &len);
    if (!data) return false;
    /* (written so a big file can't wrap the sum on a 32-bit size_t) */
    bool fits = addr <= m->size && len <= m->size - addr;
    if (fits) {
        memcpy(m->data + addr, data, len);
        if (out_len) *out_len = len;
    }
    free(data);
    return fits;
}
