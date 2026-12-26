// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// The Next's FPGA boot ROM (roms/nextboot.rom, 8 KB, jnext's) built in: nx_bootrom[8192]. NX_ROMS_DIR
// names the folder (the build sets it; the PC's harness and the Pi's kernel alike).
#ifndef NX_ROMS_DIR
#error "NX_ROMS_DIR must name components/metalnext/roms"
#endif

__asm__ (".section .rodata\n"
	 ".global nx_bootrom\n"
	 ".balign 4\n"
	 "nx_bootrom:\n"
	 ".incbin \"" NX_ROMS_DIR "/nextboot.rom\"\n"
	 ".previous\n");
