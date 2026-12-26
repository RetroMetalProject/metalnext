// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmlook on the Pi: rmvideo's question after a video switch as the KEEP dialog over an app's own
// picture, in the app's name and decoration (rmlook's RMLookApp). Not for the PC's drafts: it reads rmvideo.
#ifndef RM_RMLOOKVIDEO_H
#define RM_RMLOOKVIDEO_H

#include <circle/types.h>
#include "rmlook.h"

// FALSE when rmvideo isn't asking. rFrame: the frame as the app draws it, HDMI's at the display's size or a small one
// the GPU enlarges (under 1280 wide: drawn in 8 x 8), or with bTV the TV frame of composite or HDMI 480p and 576p (each
// row twice on composite progressive). pId: the app's folder ("celeste")
boolean RMLookVideoKeep (const TRMSurface &rFrame, boolean bTV, const char *pId);

// RMLookOverBegin's nRowsEach and bOverscan for rFrame and bTV, as RMLookVideoKeep takes them (this boot's output, its scan)
int RMLookVideoRows (const TRMSurface &rFrame, boolean bTV);
boolean RMLookVideoOverscan (void);

#endif
