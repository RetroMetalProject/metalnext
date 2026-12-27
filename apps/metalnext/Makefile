# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
#
# MetalNext: build with `tools/rpi build metalnext` in RaspMetal, or `./build.sh` in MetalNext's source release.
# A standard-library kernel on
# components/emu_platform: the lean Next emulator's core (components/metalnext, its z80emu copy in
# components/metalnext/z80emu, z80cpp at 3.5 MHz in components/metalnext/z80cpp, the Next's boot ROM from
# components/metalnext/roms) and its machine description (machine/metalnext.c); its own screens (nxui.cpp), the card
# image maker (nxmake.cpp); FILES is emu_platform's (emu_files.cpp: components/filecmd's File Commander); the screens
# are emu_platform's (emu_outer.cpp), their look rmlook's.

COMPONENTS = rmlink rmfiles rmsettings rmapps rmui rmlook rmbrowse rminput rminputui rmvideo rmsound rmnet rmnetui emu_platform metalnext filecmd rmboot \
	     rmhttps rmunzip

include ../../mk/circle-stdlib.mk

OBJS	= main.o machine/metalnext.o nxui.o emu_card.o nxmake.o nxmake_pi.o emu_files.o fm.o fmscreen.o fmkeys.o fmhost.o rmfat32.o rmimagedevice.o nx_machine.o nx_ncjoy.o nx_video.o nx_state.o nx_sound.o nx_nex.o nx_esxdos.o nx_sd.o nx_rtc.o nx_warm.o nx_ctc.o \
	  nx_bootrom.o z80emu.o nx_z80latch.o nx_cpu35.o z80.o z80n.o \
	  emu_kernel.o rmfan.o emu_screens.o emu_outer.o rminputui.o rminputui_pi.o rmui.o rmlook.o rmlookvideo.o rmbrowse.o rmlink.o rmsettings.o rmclock.o rmnet.o udpconnection.o rmnetui.o rmnetui_pi.o rmfileserver.o qrcodegen.o rmfiles.o rmimage.o rmapps.o rminput.o rmpadmap.o \
	  rmvideo.o \
	  rmsound.o usbdevicefactory.o usbgamepadxboxone.o usbgamepadxbox360.o usbgamepad8bitdo.o usbgamepadps4.o usbgamepadswitchpro.o \
	  nxget.o rmhttps.o rmunzip.o dnsclient.o tcpconnection.o	# NextZXOS's download (nxget.h; Circle's DNS and TCP patched: 0005, 0006)

C_STANDARD = -std=gnu17

VPATH        += $(RASPMETAL)/components/metalnext/z80emu $(RASPMETAL)/components/metalnext/z80cpp
EXTRAINCLUDE += -I$(RASPMETAL)/components/metalnext/z80emu -I$(RASPMETAL)/components/metalnext/z80cpp \
		-I$(RASPMETAL)/components/emu_platform/compat -I$(RASPMETAL)/build/art
CFLAGS       += -DNX_ROMS_DIR='"$(RASPMETAL)/components/metalnext/roms"'	# the boot ROM built in (nx_bootrom.c)

# rmnet (the cable or Wi-Fi, as the launcher) and NETWORK (rmnetui), the Wi-Fi libraries before
# circle-stdlib's own list; the DHCP fix (patches/circle/0002) through udpconnection.o
DEFINE	+= -DEMU_RMNET
EXTRALIBS = $(CIRCLEHOME)/addon/wlan/hostap/wpa_supplicant/libwpa_supplicant.a $(CIRCLEHOME)/addon/wlan/libwlan.a \
	    $(CIRCLEHOME)/lib/sound/libsound.a

EXTRACLEAN = machine/*.o machine/*.d

include $(CIRCLEHOME)/Rules.mk
include ../../mk/mbedtls.mk
include ../../mk/circle-stdlib-end.mk

include art/logo.mk				# the logo, made at build time (build/art/nxlogo.h)
nxui.o nxui.d: $(NXLOGO_H)			# .d too: Circle's rules make it first (-MG), which named a missing header bare

-include $(DEPS)
