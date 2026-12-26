# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
#
# For kernels that use the C and C++ standard libraries, in place of mk/circle.mk. An app's
# Makefile:
#
#     COMPONENTS = rmlink rmfiles
#     include ../../mk/circle-stdlib.mk
#     OBJS = main.o kernel.o rmlink.o rmfiles.o
#     include $(CIRCLEHOME)/Rules.mk
#     include ../../mk/circle-stdlib-end.mk
#     -include $(DEPS)
#
# MetalNext's release's build.sh configures and builds third_party/circle-stdlib in place; tools/rpi build
# builds a copy per model, build/rpi<RASPPI>/circle-stdlib, and gives make CIRCLE_STDLIB=<that copy>. Its
# Config.mk (written by its configure) sets CIRCLEHOME to its own Circle, the same commit as
# third_party/circle, built there with STDLIB_SUPPORT = 3.

RASPMETAL     := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
CIRCLE_STDLIB := $(RASPMETAL)/third_party/circle-stdlib

include $(CIRCLE_STDLIB)/Config.mk

AARCH     ?= 64
TOOLCHAIN ?= $(HOME)/opt/arm-gnu-toolchain-15.2.rel1-x86_64-aarch64-none-elf
PREFIX64  ?= $(TOOLCHAIN)/bin/aarch64-none-elf-

# As mk/circle.mk: the build ID, strict alignment (Device-memory framebuffers), components, patches
RM_BUILD  := $(shell git -C $(RASPMETAL) describe --always --dirty --exclude='*' 2>/dev/null || echo unknown)
DEFINE    += -DRM_BUILD=\"$(RM_BUILD)\"
CFLAGS    += -mstrict-align
# Source paths relative to the repository (__FILE__ in Circle's assert, debug information), so a kernel doesn't
# depend on the folder it is built in (MetalNext's release builds the same bytes anywhere: 161a)
CFLAGS    += -ffile-prefix-map=$(RASPMETAL)/=
VPATH        = $(addprefix $(RASPMETAL)/components/,$(COMPONENTS)) $(RASPMETAL)/build/circle-patched/lib/usb \
               $(RASPMETAL)/build/circle-patched/lib/net
INCLUDE      := -I $(RASPMETAL)/build/circle-patched/include $(INCLUDE)
EXTRAINCLUDE += $(addprefix -I$(RASPMETAL)/components/,$(COMPONENTS)) -I$(RASPMETAL)/build/web
