#pragma once
/*
 * Little- and big-endian integers in byte buffers (file formats, network
 * protocols, PCI configuration space, guest memory), whatever the host's
 * byte order and alignment.
 */
#include <stdint.h>

static inline uint16_t gemu_get_le16(const uint8_t *p) {
    return (uint16_t)(p[0] | p[1] << 8);
}
static inline uint32_t gemu_get_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline uint16_t gemu_get_be16(const uint8_t *p) {
    return (uint16_t)(p[0] << 8 | p[1]);
}
static inline uint32_t gemu_get_be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static inline uint64_t gemu_get_be64(const uint8_t *p) {
    return (uint64_t)gemu_get_be32(p) << 32 | gemu_get_be32(p + 4);
}

static inline void gemu_put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static inline void gemu_put_le32(uint8_t *p, uint32_t v) {
    gemu_put_le16(p, (uint16_t)v);
    gemu_put_le16(p + 2, (uint16_t)(v >> 16));
}
static inline void gemu_put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static inline void gemu_put_be32(uint8_t *p, uint32_t v) {
    gemu_put_be16(p, (uint16_t)(v >> 16));
    gemu_put_be16(p + 2, (uint16_t)v);
}
