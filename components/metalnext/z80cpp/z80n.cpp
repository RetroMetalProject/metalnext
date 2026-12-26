// SPDX-License-Identifier: GPL-3.0-or-later
//
// RASPMETAL (MetalNext): the ZX Spectrum Next's Z80N instructions in z80cpp's ED decoder, from jnext's
// src/cpu/z80n_ext.cpp (5e92871, GPL-3.0; its comments cite the VHDL, t80n_mcode.vhd): the same results, flags,
// MEMPTR and timing. jnext's FUSE calls map onto z80cpp's callbacks: fuse_z80_readbyte / writebyte are peek8 / poke8,
// readport / writeport inPort / outPort, contend_read_no_mreq / contend_write_no_mreq addressOnBus, and its
// `tstates += n` (internal cycles with nothing on the bus) idle (). The ED prefix's and the opcode's fetches (8
// T-states) are z80cpp's own.
#include "z80.h"

static inline bool ParityEven(uint8_t v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (v & 1) == 0;
}

bool Z80::decodeZ80N(uint8_t opCode)
{
    const uint8_t C = 0x01, P = 0x04, X = 0x08, H = 0x10, Y = 0x20, Z = 0x40, S = 0x80;

    // The LDIX family's flags (z80n_ext.cpp's ldi_family_flags): S Z C kept, P from BC, X Y from the byte plus A
    auto ldiFlags = [&](uint8_t t) {
        const uint8_t lookup = (uint8_t) (t + regA);
        uint8_t f = getFlags() & (C | Z | S);
        if (REG_BC != 0) f |= P;
        if (lookup & 0x08) f |= X;
        if (lookup & 0x02) f |= Y;
        setFlags(f);
        flagQ = true;
        incDecZ = REG_BC != 0;
    };
    // The LDIX family's byte: written when it isn't A, else three idle T-states on DE
    auto ldiMove = [&](uint16_t from) -> uint8_t {
        const uint8_t t = Z80opsImpl->peek8(from);
        if (t != regA) {
            Z80opsImpl->poke8(REG_DE, t);
        } else {
            Z80opsImpl->addressOnBus(REG_DE, 3);
        }
        return t;
    };
    // The repeating ones: back two bytes while BC isn't 0, with seven internal T-states on the old DE, else two
    auto ldiRepeat = [&](uint16_t de) {
        if (REG_BC != 0) {
            REG_PC = (uint16_t) (REG_PC - 2);
            Z80opsImpl->addressOnBus(de, 7);
        } else {
            Z80opsImpl->addressOnBus(de, 2);
        }
    };

    switch (opCode) {
        case 0x23: // SWAPNIB
            regA = (uint8_t) ((regA << 4) | (regA >> 4));
            return true;
        case 0x24: { // MIRROR A
            uint8_t a = regA, r = 0;
            for (int i = 0; i < 8; i++) { r = (uint8_t) ((r << 1) | (a & 1)); a >>= 1; }
            regA = r;
            return true;
        }
        case 0x27: { // TEST n
            const uint8_t t = regA & Z80opsImpl->peek8(REG_PC);
            REG_PC++;
            uint8_t f = H;
            if (t & 0x80) f |= S;
            if (t == 0) f |= Z;
            if (ParityEven(t)) f |= P;
            f |= t & (X | Y);
            setFlags(f);
            flagQ = true;
            return true;
        }
        case 0x28: // BSLA DE,B
            REG_DE = (uint16_t) ((uint32_t) REG_DE << (REG_B & 0x1F));
            return true;
        case 0x29: { // BSRA DE,B
            const unsigned sh = REG_B & 0x1F;
            const bool sign = REG_DE & 0x8000;
            if (sh >= 16) REG_DE = sign ? 0xFFFF : 0;
            else if (sh != 0) REG_DE = (uint16_t) ((REG_DE >> sh) | (sign ? (0xFFFFu << (16 - sh)) : 0));
            return true;
        }
        case 0x2A: // BSRL DE,B
            REG_DE = (uint16_t) (REG_DE >> (REG_B & 0x1F));
            return true;
        case 0x2B: { // BSRF DE,B
            const unsigned sh = REG_B & 0x1F;
            if (sh >= 16) REG_DE = 0xFFFF;
            else if (sh != 0) REG_DE = (uint16_t) ((REG_DE >> sh) | (0xFFFFu << (16 - sh)));
            return true;
        }
        case 0x2C: { // BRLC DE,B
            unsigned r = REG_B & 0x1F;
            if (r != 0) {
                r &= 0x0F;
                REG_DE = (uint16_t) ((REG_DE << r) | (REG_DE >> (16 - r)));
            }
            return true;
        }
        case 0x30: // MUL D,E
            REG_DE = (uint16_t) (REG_D * REG_E);
            return true;
        case 0x31: // ADD HL,A
        case 0x32: // ADD DE,A
        case 0x33: { // ADD BC,A
            RegisterPair &rp = opCode == 0x31 ? regHL : opCode == 0x32 ? regDE : regBC;
            rp.word = (uint16_t) (rp.word + regA);
            carryFlag = false;
            flagQ = true;
            return true;
        }
        case 0x34: // ADD HL,nn
        case 0x35: // ADD DE,nn
        case 0x36: { // ADD BC,nn
            const uint8_t lo = Z80opsImpl->peek8(REG_PC);
            const uint8_t hi = Z80opsImpl->peek8((uint16_t) (REG_PC + 1));
            REG_PC = (uint16_t) (REG_PC + 2);
            const uint16_t nn = (uint16_t) ((hi << 8) | lo);
            RegisterPair &rp = opCode == 0x34 ? regHL : opCode == 0x35 ? regDE : regBC;
            rp.word = (uint16_t) (rp.word + nn);
            REG_WZ = nn;
            Z80opsImpl->idle(2);
            return true;
        }
        case 0x8A: { // PUSH nn: the high byte first in the instruction
            const uint8_t hh = Z80opsImpl->peek8(REG_PC);
            const uint8_t ll = Z80opsImpl->peek8((uint16_t) (REG_PC + 1));
            REG_PC = (uint16_t) (REG_PC + 2);
            REG_SP = (uint16_t) (REG_SP - 2);
            REG_WZ = (uint16_t) ((REG_WZ & 0xFF00) | ll);
            Z80opsImpl->poke8((uint16_t) (REG_SP + 1), hh);
            Z80opsImpl->poke8(REG_SP, ll);
            Z80opsImpl->idle(3);
            return true;
        }
        case 0x90: { // OUTINB: OUT (BC),(HL); HL++ (B not decremented)
            Z80opsImpl->addressOnBus((uint16_t) ((regI << 8) | getRegR()), 1); // IR on the bus
            const uint8_t t = Z80opsImpl->peek8(REG_HL);
            Z80opsImpl->outPort(REG_BC, t);
            REG_HL++;
            return true;
        }
        case 0x91: { // NEXTREG n,n
            const uint8_t r = Z80opsImpl->peek8(REG_PC);
            const uint8_t v = Z80opsImpl->peek8((uint16_t) (REG_PC + 1));
            REG_PC = (uint16_t) (REG_PC + 2);
            Z80opsImpl->nextregWrite(r, v);
            Z80opsImpl->idle(6);
            return true;
        }
        case 0x92: { // NEXTREG n,A
            const uint8_t r = Z80opsImpl->peek8(REG_PC);
            REG_PC++;
            Z80opsImpl->nextregWrite(r, regA);
            Z80opsImpl->idle(6);
            return true;
        }
        case 0x93: { // PIXELDN: one 8-bit add over the band, row and cell-row fields
            const uint8_t h = REG_H, l = REG_L;
            const uint8_t inc = (uint8_t) ((((h & 0x18) << 3) | ((l & 0xE0) >> 2) | (h & 0x07)) + 1);
            REG_H = (uint8_t) ((h & 0xE0) | (((inc >> 6) & 3) << 3) | (inc & 7));
            REG_L = (uint8_t) ((l & 0x1F) | (((inc >> 3) & 7) << 5));
            return true;
        }
        case 0x94: { // PIXELAD
            const uint8_t d = REG_D, e = REG_E;
            REG_H = (uint8_t) (0x40 | ((d & 0xC0) >> 3) | (d & 0x07));
            REG_L = (uint8_t) (((d & 0x38) << 2) | (e >> 3));
            return true;
        }
        case 0x95: // SETAE
            regA = (uint8_t) (0x80 >> (REG_E & 7));
            return true;
        case 0x98: { // JP (C)
            const uint8_t v = Z80opsImpl->inPort(REG_BC);
            REG_PC = (uint16_t) ((REG_PC & 0xC000) | (v << 6));
            return true;
        }
        case 0xA4: // LDIX
        case 0xAC: { // LDDX
            const uint8_t t = ldiMove(REG_HL);
            const uint16_t de = REG_DE;
            REG_DE++;
            REG_HL = (uint16_t) (opCode == 0xA4 ? REG_HL + 1 : REG_HL - 1);
            REG_BC--;
            ldiFlags(t);
            Z80opsImpl->addressOnBus(de, 2);
            return true;
        }
        case 0xA5: { // LDWS: (DE) = (HL); L++, D++ with INC's flags but P from the last LDIX's BC
            const uint8_t t = Z80opsImpl->peek8(REG_HL);
            Z80opsImpl->poke8(REG_DE, t);
            REG_L++;
            const uint8_t d = (uint8_t) (REG_D + 1);
            uint8_t f = getFlags() & C;
            if (d & 0x80) f |= S;
            if (d == 0) f |= Z;
            if (d & 0x08) f |= X;
            if (d & 0x02) f |= Y;
            if (incDecZ) f |= P;
            REG_D = d;
            setFlags(f);
            flagQ = true;
            return true;
        }
        case 0xB4: // LDIRX
        case 0xBC: // LDDRX
        case 0xB6: { // LDIRSCALE (as jnext: LDIRX's steps)
            const uint8_t t = ldiMove(REG_HL);
            const uint16_t de = REG_DE;
            REG_DE++;
            REG_HL = (uint16_t) (opCode == 0xBC ? REG_HL - 1 : REG_HL + 1);
            REG_BC--;
            ldiFlags(t);
            ldiRepeat(de);
            return true;
        }
        case 0xB7: { // LDPIRX: the byte from HL's 8-byte row at DE's low 3 bits; HL kept
            const uint8_t t = ldiMove((uint16_t) ((REG_HL & 0xFFF8) | (REG_DE & 7)));
            const uint16_t de = REG_DE;
            REG_DE++;
            REG_BC--;
            incDecZ = REG_BC != 0;
            const uint8_t q = (uint8_t) (REG_B | t);
            uint8_t f = getFlags() & (S | Z | C);
            if (q & 0x08) f |= X;
            if (q & 0x02) f |= Y;
            if (incDecZ) f |= P;
            setFlags(f);
            flagQ = true;
            REG_WZ = (uint16_t) ((REG_WZ & 0xFF00) | 0xB7);
            ldiRepeat(de);
            return true;
        }
        case 0xFB: // LOOP (as jnext: nothing beyond its fetches)
            return true;
        default:
            return false;
    }
}
