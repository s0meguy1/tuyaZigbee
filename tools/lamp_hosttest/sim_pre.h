/* Included in front of every source file of the pretend lamp (gcc -include). */
#pragma once

/* The chip's registers live at 0x800000. Here they are an array, one per lamp,
 * and a 32-bit register is 32 bits wide although this PC's long is not. */
#include "chip_8258/bsp.h"
extern unsigned char sim_regs[0x1000];
#undef REG_BASE_ADDR
#undef REG_ADDR32
#undef write_reg32
#undef read_reg32
#define REG_BASE_ADDR           (&sim_regs[0])
#define REG_ADDR32(a)           (*(volatile unsigned int*) (REG_BASE_ADDR + (a)))
#define write_reg32(addr,v)     (*(volatile unsigned int*) (REG_BASE_ADDR + (addr)) = (unsigned int)(v))
#define read_reg32(addr)        (*(volatile unsigned int*) (REG_BASE_ADDR + (addr)))

#include "comm_cfg.h"
#include "tl_common.h"

/* The real one writes a register and never comes back. Here it has to leave the
 * lamp's code, which a register write cannot do. */
extern void sim_reset(void);
#undef SYSTEM_RESET
#define SYSTEM_RESET()          sim_reset()
