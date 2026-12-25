#ifndef GEMU_IA64_CPU_ID_H
#define GEMU_IA64_CPU_ID_H
/* -cpu NAME,vendor=...,family=N,model=N,stepping=N,archrev=N: what the
 * processor reports in its CPUID registers, over the CPU model's own.
 * Zero-initialized means "change nothing". */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char    vendor[17];         /* cpuid[0..1], up to 16 bytes; "" = keep */
    bool    has_family, has_model, has_stepping, has_archrev;
    uint8_t family;             /* cpuid[3] bits 31:24 */
    uint8_t model;              /*           23:16 */
    uint8_t stepping;           /*           15:8, "revision" in the SDM */
    uint8_t archrev;            /*           39:32 */
} Ia64CpuId;

#endif
