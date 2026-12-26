// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// z80emu built a second time, its reads keeping the SRAM's port-A data latch (GH #587, jnext 1.5; z80user.h's
// NX_LATCH, nx.h): nx_machine.c runs it while a slot reads a page nothing answers, so the other programs pay nothing
// for it (about 4 % a frame when every read keeps it: of the 397 only The Galician Job maps one, NextDAW's
// games do). Its functions renamed; rm_incdecz, the Z80N's IncDecZ latch, is the other build's.
#define NX_LATCH
#define Z80Reset			Z80ResetLatch
#define Z80Interrupt			Z80InterruptLatch
#define Z80NonMaskableInterrupt		Z80NonMaskableInterruptLatch
#define Z80Emulate			Z80EmulateLatch
#include "z80emu/z80emu.c"
