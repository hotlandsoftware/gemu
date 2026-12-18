#pragma once
/*
 * CRC-32 as zip, PNG and Ethernet's FCS compute it (reflected 0x04C11DB7,
 * complemented in and out), by the bundled 7-Zip decoder's table-driven code
 * (core/src/crc32.c).  Chain calls by passing the last result: start at 0.
 */
#include <stddef.h>
#include <stdint.h>

uint32_t gemu_crc32(uint32_t crc, const void *data, size_t len);
