// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
// Stand-in for the ESP32 version's cvbs_fb.h: only the colour type that emu_machine_t's `color` returns.
// On HDMI the platform prefers a machine's `color_rgb`.
#ifndef RM_COMPAT_CVBS_FB_H
#define RM_COMPAT_CVBS_FB_H
#include <stdint.h>

// cvbs_fb's debug tag, which the glue sets to the frame's phase; written and never read here
#ifdef __cplusplus
extern "C" volatile uint32_t cvbsfb_debug_tag;
#else
extern volatile uint32_t cvbsfb_debug_tag;
#endif
typedef struct
{
	float y, u, v;			// Y 0..1; U, V as cvbs_fb's: U = 0.493 (B - Y), V = 0.877 (R - Y)
} cvbsfb_yuv_t;
#endif
