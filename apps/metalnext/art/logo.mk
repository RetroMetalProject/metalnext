# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
#
# MetalNext's logo on ABOUT: build/art/nxlogo.h made from metalnext-logo.png by tools/logo2c.py at the
# sizes nxui.cpp draws (megabytes of text, so made at build time, not kept in git). The logo is 5:1 (1280 x 256):
# 480 x 96 at 720p and 720 x 144 at 1080p, 32 rows on
# composite (64 interlaced), 360 wide on NTSC's narrow pixels and 300 on PAL's. Included by the kernel's Makefile;
# `tools/rpi draft metalnext` runs it on its own (host/draft.txt's make line), with RASPMETAL the repository's root.
NXLOGO_H     = $(RASPMETAL)/build/art/nxlogo.h
NXLOGO_SIZES = 480x96 720x144 360x32 300x32 360x64 300x64

$(NXLOGO_H): $(RASPMETAL)/apps/metalnext/art/metalnext-logo.png $(RASPMETAL)/tools/logo2c.py $(RASPMETAL)/apps/metalnext/art/logo.mk
	@mkdir -p $(dir $@)
	python3 $(RASPMETAL)/tools/logo2c.py $< nxlogo $(NXLOGO_SIZES) > $@.tmp && mv $@.tmp $@
