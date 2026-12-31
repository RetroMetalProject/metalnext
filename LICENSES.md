# Licences

MetalNext 0.5.12.1 beta, build 3c67d027. Everything here not listed below is MetalNext's own: **GPL-3.0-or-later**, Copyright (c) 2026
David Crespo Tascón (`COPYING`).

**The kernel as a whole is GPL-3.0-only:** z80cpp names version 3 of the GPL without "or later".

| Path | Licence | Notes |
|---|---|---|
| `components/metalnext/nx_nex.c`, `nx_warm.c`, `nx_ctc.c`, `nx_rtc.c`, `nx_sd.c` | GPL-3.0-or-later | Ports of jnext's code: Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors; each header names the jnext files it follows (github.com/jorgegv/jnext, `5e92871`) |
| `components/metalnext/nx_machine.c`, `nx_video.c`, `nx_cpu35.cpp`, `nx_sound.c`, `nx_esxdos.c` | GPL-3.0-or-later | Follow jnext's code in part, the same two copyright lines; each header names the parts |
| `components/metalnext/z80cpp/` | GPL-3.0 ("GPL 3", without "or later") | José Luis Sánchez's z80cpp (github.com/jsanchezv/z80cpp); `z80n.cpp`, the Z80N's instructions, from jnext's `src/cpu/z80n_ext.cpp` (GPL-3.0-or-later). Our changes are marked `RASPMETAL` (`NOTICE`) |
| `components/metalnext/z80emu/` | "This code is free, do whatever you want with it" (Lin Ke-Fong) | z80emu 1.1.3; `z80user.h` and `z80config.h` are ours; our changes to the rest are marked `RASPMETAL` |
| `components/metalnext/roms/nextboot.rom` | GPL-3.0-or-later | The ZX Spectrum Next's 8 KB boot ROM, as the emulator jnext ships it (github.com/jorgegv/jnext, `roms/nextboot.rom`), SHA-256 `ee0b99c56b2c4cf72152662288f274483f8380865df0cbdcf3774f7974494798`. Byte-identical to SpecNext's FPGA core's `cores/zxnext/src/rom/bootrom.vhd` (a byte array; gitlab.com/SpectrumNext/ZX_Spectrum_Next_FPGA, GPL-3.0). Its source is the TBBlue firmware's loader, `src/firmware/loader/` in gitlab.com/thesmog358/tbblue ("Copyright 2020 Garry Lancaster, Fabio Belavenuto & Victor Trucco", GPL-3.0-or-later); which commit of it built these bytes has not been verified |
| `components/rmui/fonts/` | Public domain | Made by `tools/psf2c.py` from console-setup's Terminus Bold and VGA fonts ("All console fonts are public domain by nature"), and `fixed5x7.h` by `tools/pcf2c.py` from X11's font-misc-misc ("Public domain font.  Share and enjoy."), its zero our own |
| `components/rmnetui/web/*.woff2` | Public domain | The file server's page's web fonts, made by `tools/bitmap2woff.py` from the Terminus fonts above |
| `components/rmnetui/qrcodegen.c`, `qrcodegen.h` | MIT | Project Nayuki's QR Code generator library (github.com/nayuki/QR-Code-generator, `v1.8.0`), unchanged; its notice in each file |
| `apps/metalnext/art/metalnext-logo.png` (and `build/art/nxlogo.h`, made from it) | **Not under the GPL:** Copyright (c) 2026 David Crespo Tascón, all rights reserved | MetalNext's logo. It travels with MetalNext's own copies, the program and this source; a modified version uses its own name and logo (GPLv3 §7(e)) |
| `components/rmunzip/tinfl.h` | Public domain (Rich Geldreich's unlicense statement, at the file's end) | tinfl v1.11, the inflate-only part of miniz, as PhysicsFS 3.2.0's `physfs_miniz.h` carries it; our changes marked `RASPMETAL` (`NOTICE`) |
| `components/rmhttps/rmroots.h` | Root CA certificates, published for anyone to embed | ISRG Root X1 and USERTrust ECC Certification Authority, as C strings |
| `third_party/mbedtls/` | Apache-2.0 OR GPL-2.0-or-later (its `LICENSE`) | Mbed TLS (github.com/Mbed-TLS/mbedtls), compiled by `mk/mbedtls.mk` with `components/rmhttps/rmtls_config.h`: NextZXOS's download over HTTPS |
| `third_party/circle/` | GPL-3.0-or-later | Circle (Rene Stange), github.com/rsta2/circle; its `addon/fatfs` (FatFs by ChaN) has its own BSD-style licence, and its `boot/armstub/armstub8.S` (built into `armstub8-rpi4.bin`, the Pi 4's start code on the card; Raspberry Pi (Trading) Ltd and Stephen Warren, modified for Circle) BSD-3-Clause |
| `third_party/circle-stdlib/` | GPL-3.0 | circle-stdlib (Stephan Mühlstrasser), github.com/smuehlst/circle-stdlib |
| `third_party/circle-newlib/` | Its files' own, mostly BSD-style (`COPYING.NEWLIB`) | newlib for Circle, github.com/smuehlst/circle-newlib |
| `third_party/circle/addon/wlan/` | Circle's own files GPL-3.0-or-later; the Broadcom Wi-Fi driver ported from Plan 9 (`ether4330.c` and its glue) "GNU General Public License ... version 2" (`addon/wlan/Plan9License`, UC Berkeley's release of Plan 9) | Circle's Wi-Fi add-on, linked by MetalNext since 0.5.4 beta (NETWORK); distributed as part of Circle |
| `third_party/hostap/` | BSD (its `COPYING`) | hostap's WPA supplicant (github.com/rsta2/hostap), linked by MetalNext since 0.5.4 beta for Wi-Fi |

The commits of the five third-party repositories are in `third_party.txt`; each is an unmodified fork in the
RetroMetalProject organisation.
