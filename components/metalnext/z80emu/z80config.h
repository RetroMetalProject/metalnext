/* SPDX-License-Identifier: GPL-3.0-or-later
/* Copyright (c) 2026 David Crespo Tascón
 *
 * z80config.h for MetalNext: z80emu's defaults but for HALT and EI, which stop; its undocumented flags; the
 * Z80N's ED instructions (RM_Z80N, our addition to z80emu.c, marked RASPMETAL there); the operand of a condition
 * not met read.
 */
#ifndef __Z80CONFIG_INCLUDED__
#define __Z80CONFIG_INCLUDED__

#define RM_Z80N

/* HALT returns to the machine, which keeps the CPU halted to its next event (nx_machine.c) */
#define Z80_CATCH_HALT
#define Z80_STATUS_FLAG_HALT	Z80_STATUS_HALT		/* the name z80emu.c uses for z80emu.h's */

/* EI as the run's last instruction returns to the machine too: the DMA may take the bus before the next instruction, and
 * the machine keeps EI's grace (no interrupt at that boundary) itself (nx_machine.c; jnext's step: the DMA's slot first,
 * then the CPU). An EI inside a run goes on: the run already ends at the next request's edge or DMA slot */
#define Z80_CATCH_EI
#define Z80_STATUS_FLAG_EI	Z80_STATUS_EI

/* A condition not met still reads the operand (JP cc, CALL cc, JR cc, DJNZ): the bus cycle is there, and at 28 MHz
 * each read waits a T-state (jnext's contend_read with sram_wait28: the boot's lead) */
#define Z80_FALSE_CONDITION_FETCH

#endif
