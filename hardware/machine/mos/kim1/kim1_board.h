#pragma once
/*
 * The KIM-1 machine's own (machine_kim1.c), for its parts in kim1/: the
 * bus as the CPU sees it, the ST key's NMI, the 6530s put back as RS leaves
 * them, and the panel to the window.
 */
#include "kim1.h"

/* The bus, as the CPU reads and writes it (memory watchpoints checked). */
uint8_t kim1_mem_read(uint16_t addr, void *ud);
void    kim1_mem_write(uint16_t addr, uint8_t val, void *ud);
/* The ST key: a pulse on the board's nmi line. */
void    kim1_nmi(Kim1State *s);
/* The 6530s reset, and left as the monitor's setup would leave them. */
void    kim1_reset_rriots(Kim1State *s);
/* The panel to the window, unless it shows this already. */
void    kim1_present(Kim1State *s);
