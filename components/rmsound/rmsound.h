// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmsound: an emulator's sound, a frame at a time, on this boot's output: HDMI's
// sound, or the 4-pole jack's (Circle's PWM) with composite or when chosen, 48 kHz stereo. Each frame's mono samples
// (or stereo frames) are stretched to the frame's share of 48 kHz, linear between neighbours,
// and a servo holds about
// 50 ms queued by stretching them by up to 1 % more or less (the machine's clock and the display's
// never quite agree). After a pause of the frames (a menu, a load: 40 ms without one, four fifths of the
// queue) it starts again from 50 ms of silence, not from an empty queue. Moved from emu_platform (the Master System's), for
// ESPectrum too. An app may ask Start for a shorter queue and DMA chunk (pixphant01).
#ifndef RM_RMSOUND_H
#define RM_RMSOUND_H

#include <circle/interrupt.h>
#include <circle/sound/soundbasedevice.h>
#include <circle/types.h>
#include <stdint.h>

#define RMSOUND_HZ		48000
#define RMSOUND_TARGET		2400		// frames queued: 50 ms
#define RMSOUND_CHUNK		(384 * 4)	// words the DMA takes at a time: 768 frames, 16 ms (HDMI: a multiple of 384)
#define RMSOUND_KNEE		24576		// SetGain's limiter: three quarters of full scale

class CRMSound
{
public:
	CRMSound (CInterruptSystem *pInterrupt);
	~CRMSound (void);

	// bJack: the 4-pole jack (PWM: with composite, or chosen on HDMI), else HDMI. FALSE if it didn't start (logged).
	// nTarget: the frames the servo keeps queued; nChunk: the words the DMA takes at a time (a stereo frame
	// is two), a multiple of 384 for HDMI. The queue must stay above a chunk between two frames' pushes
	boolean Start (boolean bJack, unsigned nTarget = RMSOUND_TARGET, unsigned nChunk = RMSOUND_CHUNK);
	// The output changed while running (SETTINGS' AUDIO OUTPUT): this one stopped (its DMA
	// let finish its chunk), the other started with Start's queue and chunk, from silence. FALSE if it didn't start
	boolean Switch (boolean bJack);
	void Stop (void);
	// The board has the 3.5 mm jack (the Pi 2, 3 and 4 B, the 3 A+; not the 400, the Zero 2 W, the Pi 5 family)
	static boolean HasJack (void);
	unsigned GetTarget (void) const		{ return m_nTarget; }
	boolean IsStarted (void) const		{ return m_pDevice != 0; }
	boolean IsJack (void) const		{ return m_bJack; }
	const char *GetName (void) const	{ return m_bJack ? "the jack's sound" : "HDMI sound"; }

	// One frame: nSamples mono samples, to last nOutFrames at 48 kHz (the frame's time); call it every
	// frame while the machine runs. nChannels 2: nSamples stereo frames, left and right
	// interleaved, each side stretched the same way
	void PushFrame (const int16_t *pSamples, int nSamples, unsigned nOutFrames, unsigned nChannels = 1);
	// A 440 Hz square wave at a quarter of full scale in place of the frames' samples, for nMs (never with the gain)
	void SetTone (unsigned nMs);
	// The frames' samples times nGain (1 to 8; 1, the default, as they are), through a soft limiter: untouched up to
	// RMSOUND_KNEE, louder ones rounded off towards full scale, never clipped (MetalNext 2x
	// on HDMI, 4x on composite)
	void SetGain (unsigned nGain);
	unsigned GetGain (void) const		{ return m_nGain; }
	// Stereo frames mixed down: each pair's two sides averaged into both (SETTINGS' AUDIO CHANNELS)
	void SetMono (boolean bMono)		{ m_bMono = bMono; }
	boolean IsMono (void) const		{ return m_bMono; }
	// A stream instead of frames (the 240p Test Suite's): nFrames stereo frames (left, right)
	// queued as they are, at 48 kHz: no stretching, no servo, no tone; the caller keeps the queue filled
	// (GetQueued) and never mixes this with PushFrame
	void WriteStereo (const int16_t *pFrames, unsigned nFrames);

	// Figures: the underruns since ResetStats, the rest since ResetPeaks (or ResetStats)
	unsigned GetQueued (void) const;	// frames queued now
	unsigned GetUnderruns (void) const	{ return m_nUnderruns; }	// the queue found dry
	int GetStretchMin (void) const		{ return m_nStretchMin; }	// the servo's correction, frames
	int GetStretchMax (void) const		{ return m_nStretchMax; }
	int GetPeak (void) const		{ return m_nPeak; }		// the loudest sample pushed
	int GetOutPeak (void) const		{ return m_nOutPeak; }		// the loudest sent, after the gain and limiter
	int TakeOsdPeak (void)			{ const int n = m_nOsdPeak; m_nOsdPeak = 0; return n; }	// the same since the last take (the OSD's)
	void ResetPeaks (void);
	void ResetStats (void);

private:
	CInterruptSystem	*m_pInterrupt;
	CSoundBaseDevice	*m_pDevice;
	boolean			m_bJack;
	unsigned		m_nTarget;		// frames queued, the servo's aim
	unsigned		m_nChunk;		// words the DMA takes at a time (Start's)
	u64			m_nPushTime;
	int			m_nQueueAvg;		// the queue's level, averaged: 64 times frames
	int			m_nStretch;
	int			m_nStretchMin, m_nStretchMax;
	unsigned		m_nUnderruns;
	int			m_nPeak;
	int			m_nOutPeak;
	int			m_nOsdPeak;
	unsigned		m_nGain;
	boolean			m_bMono;
	u64			m_nToneUntil;
	unsigned		m_nTonePhase;
};

#endif
