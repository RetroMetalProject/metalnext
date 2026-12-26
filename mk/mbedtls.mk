# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
#
# Mbed TLS 3.6 (third_party/mbedtls, a pinned submodule) for a standard-library app: include this between
# Circle's Rules.mk and mk/circle-stdlib-end.mk (it adds its library to EXTRALIBS, which the end fragment links).
# Its library/*.c are compiled with the app's own C flags into build/rpi<model>/mbedtls/,
# configured by components/rmhttps/rmtls_config.h. Mbed TLS's own Makefile is not used: its rules name scripts from
# its nested `framework` submodule, which isn't fetched (the tag carries the generated files).

MBEDTLS_DIR    := $(RASPMETAL)/third_party/mbedtls
MBEDTLS_OUT    := $(RASPMETAL)/build/rpi$(RASPPI)/mbedtls
MBEDTLS_CONFIG := $(RASPMETAL)/components/rmhttps/rmtls_config.h
MBEDTLS_LIB    := $(MBEDTLS_OUT)/libmbedtls-rm.a

ifeq ($(wildcard $(MBEDTLS_DIR)/library/ssl_tls.c),)
$(error third_party/mbedtls is not checked out: git submodule update --init --depth 1 third_party/mbedtls)
endif

# sorted byte by byte: wildcard's own order follows the locale (en_US puts md5.c before md.c, C after), and the
# library's member order changes the kernel's layout (a GitHub release must be the bench's bytes)
MBEDTLS_SRCS   := $(sort $(wildcard $(MBEDTLS_DIR)/library/*.c))
MBEDTLS_OBJS   := $(patsubst $(MBEDTLS_DIR)/library/%.c,$(MBEDTLS_OUT)/%.o,$(MBEDTLS_SRCS))
MBEDTLS_FLAGS  := -I$(MBEDTLS_DIR)/include -I$(MBEDTLS_DIR)/library -I$(dir $(MBEDTLS_CONFIG)) \
		  -DMBEDTLS_CONFIG_FILE='"rmtls_config.h"' -ffile-prefix-map=$(MBEDTLS_DIR)/=third_party/mbedtls/

# The app's own files see Mbed TLS's headers with the same configuration; the library is linked
INCLUDE        += -I $(MBEDTLS_DIR)/include
DEFINE         += -DMBEDTLS_CONFIG_FILE='"rmtls_config.h"'
EXTRALIBS      += $(MBEDTLS_LIB)

$(MBEDTLS_OUT)/%.o: $(MBEDTLS_DIR)/library/%.c $(MBEDTLS_CONFIG)
	@mkdir -p $(MBEDTLS_OUT)
	@echo "  CC    mbedtls/$(notdir $@)"
	@$(CC) $(CFLAGS) $(C_STANDARD) $(MBEDTLS_FLAGS) -w -c -o $@ $<

# Circle's image rule reads its prerequisites when Rules.mk is parsed, before EXTRALIBS has the library
$(TARGET).img: $(MBEDTLS_LIB)

# made again when this fragment changes (its order of members), not only when an object does
$(MBEDTLS_LIB): $(MBEDTLS_OBJS) $(RASPMETAL)/mk/mbedtls.mk
	@echo "  AR    $(notdir $@)"
	@rm -f $@
	@$(AR) cr $@ $(MBEDTLS_OBJS)
