# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
#
# After Circle's Rules.mk in a standard-library kernel (mk/circle-stdlib.mk): newlib's headers first,
# and its libraries with Circle's, as circle-stdlib's samples do. EXTRALIBS: an app's own, before them.
INCLUDE := $(CIRCLE_STDLIB_INCLUDES) $(INCLUDE)
LIBS    := $(EXTRALIBS) $(CIRCLE_STDLIB_LIBS)

# the file server's page (components/rmnetui/web/: HTML, CSS, the script, the web fonts) as a header, made at
# build time by tools/web2c.py into build/web/fsweb.h, for the apps with rmnetui
ifneq ($(filter rmnetui,$(COMPONENTS)),)
FSWEB_H := $(RASPMETAL)/build/web/fsweb.h
$(FSWEB_H): $(wildcard $(RASPMETAL)/components/rmnetui/web/*) $(RASPMETAL)/tools/web2c.py
	@mkdir -p $(dir $@)
	python3 $(RASPMETAL)/tools/web2c.py $(RASPMETAL)/components/rmnetui/web > $@.tmp && mv $@.tmp $@
rmfileserver.o rmfileserver.d: $(FSWEB_H)	# .d too: Circle's rules make it first (-MG), which named a missing header bare
endif
