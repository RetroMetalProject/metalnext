# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
#
# newlib's AWK_UNIQUE_OBJS (its newlib/Makefile.am), which lists the objects libc.a and libm.a are made of, each name
# once, with a fixed order. newlib's own prints them with `for (i in objs)`, whose order is awk's hash order: another
# awk (mawk 1.3.4 20260129 here, Ubuntu 24.04's on GitHub) puts the archives' members in another order, the linker
# takes them in that order, and the kernel's layout moves. The same objects are kept (of two with one name,
# the later in the list), printed in the list's order. tools/rpi build and the public repositories' build.sh make
# libc.a and libm.a again with it, in newlib's own folder (AWK_UNIQUE_OBJS="awk -f <full path>"), and install them.
{
	for (i = NF; i > 0; --i) {
		count = split($i, parts, "/")
		name = parts[count]
		if (!(name in seen)) {
			objs[i] = $i
			seen[name] = 1
		}
	}
	for (i = 1; i <= NF; i++)
		if (i in objs)
			print objs[i]
}
