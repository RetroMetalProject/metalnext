// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmsound: see rmsound.h.
#include "rmsound.h"

#include <circle/logger.h>
#include <circle/machineinfo.h>
#include <circle/sound/hdmisoundbasedevice.h>
#include <circle/sound/pwmsoundbasedevice.h>
#include <circle/timer.h>
#if RASPPI >= 5
#include "rmvideo.h"
#endif

static const char From[] = "rmsound";

CRMSound::CRMSound (CInterruptSystem *pInterrupt)
:	m_pInterrupt (pInterrupt),
	m_pDevice (0),
	m_bJack (FALSE),
	m_nTarget (RMSOUND_TARGET),
	m_nChunk (RMSOUND_CHUNK),
	m_nPushTime (0),
	m_nQueueAvg (0),
	m_nStretch (0),
	m_nStretchMin (0),
	m_nStretchMax (0),
	m_nUnderruns (0),
	m_nPeak (0),
	m_nOutPeak (0),
	m_nOsdPeak (0),
	m_nGain (1),
	m_bMono (FALSE),
	m_nToneUntil (0),
	m_nTonePhase (0)
{
}

CRMSound::~CRMSound (void)
{
	Stop ();
}

boolean CRMSound::Start (boolean bJack, unsigned nTarget, unsigned nChunk)
{
	m_bJack = bJack;
	m_nTarget = nTarget;
	m_nChunk = nChunk;
	m_nPushTime = 0;		// the next frame starts the queue from silence (PushFrame's resume)
	if (bJack)
	{
		m_pDevice = new CPWMSoundBaseDevice (m_pInterrupt, RMSOUND_HZ, nChunk);
	}
	else
	{
		m_pDevice = new CHDMISoundBaseDevice (m_pInterrupt, RMSOUND_HZ, nChunk);
	}
	if (   m_pDevice == 0
	    || !m_pDevice->AllocateQueueFrames (4 * RMSOUND_TARGET))
	{
		CLogger::Get ()->Write (From, LogError, "%s did not start", GetName ());
		delete m_pDevice;
		m_pDevice = 0;
		return FALSE;
	}
	m_pDevice->SetWriteFormat (SoundFormatSigned16, 2);
	if (!m_pDevice->Start ())
	{
		CLogger::Get ()->Write (From, LogError, "%s did not start", GetName ());
		delete m_pDevice;
		m_pDevice = 0;
		return FALSE;
	}
#if RASPPI >= 5
	if (!bJack)
	{
		CRMVideo::FixAudioClock ();	// Circle's CTS comes from another clock on the Pi 5
	}
#endif

	return TRUE;
}

boolean CRMSound::Switch (boolean bJack)
{
	Stop ();
	if (!Start (bJack, m_nTarget, m_nChunk))
	{
		return FALSE;
	}
	CLogger::Get ()->Write (From, LogNotice, "%s now", GetName ());
	return TRUE;
}

void CRMSound::Stop (void)
{
	if (m_pDevice == 0)
	{
		return;
	}
	m_pDevice->Cancel ();		// HDMI's stops at once, the jack's at the end of the chunk it is playing
	const u64 nUntil = CTimer::GetClockTicks64 () + 200000;
	while (m_pDevice->IsActive ())
	{
		if (CTimer::GetClockTicks64 () > nUntil)
		{
			// deleting it now would trip Circle's own checks: left running, not freed (never seen)
			CLogger::Get ()->Write (From, LogError, "%s did not stop", GetName ());
			m_pDevice = 0;
			return;
		}
	}
	delete m_pDevice;
	m_pDevice = 0;
}

boolean CRMSound::HasJack (void)
{
#if RASPPI >= 5
	return FALSE;
#else
	switch (CMachineInfo::Get ()->GetMachineModel ())
	{
	case MachineModel2B:
	case MachineModel3B:
	case MachineModel3APlus:
	case MachineModel3BPlus:
	case MachineModel4B:
		return TRUE;
	default:
		return FALSE;
	}
#endif
}

void CRMSound::WriteStereo (const int16_t *pFrames, unsigned nFrames)
{
	if (m_pDevice == 0 || nFrames == 0)
	{
		return;
	}
	for (unsigned i = 0; i < 2 * nFrames; i++)
	{
		const int nAbs = pFrames[i] < 0 ? -pFrames[i] : pFrames[i];
		if (nAbs > m_nPeak)
		{
			m_nPeak = nAbs;
		}
	}
	m_pDevice->Write (pFrames, nFrames * 2 * sizeof (int16_t));
}

unsigned CRMSound::GetQueued (void) const
{
	return m_pDevice != 0 ? m_pDevice->GetQueueFramesAvail () : 0;
}

void CRMSound::ResetPeaks (void)
{
	m_nPeak = 0;
	m_nOutPeak = 0;
	m_nStretchMin = m_nStretchMax = m_nStretch;
}

void CRMSound::ResetStats (void)
{
	m_nUnderruns = 0;
	ResetPeaks ();
}

void CRMSound::SetGain (unsigned nGain)
{
	m_nGain = nGain < 1 ? 1 : nGain > 8 ? 8 : nGain;
}

// SetGain's: a sample times the gain, then a soft knee: up to RMSOUND_KNEE as it is; above, knee + R d / (d + R), R the room
// left to full scale and d how far over the knee, so the slope is 1 at the knee and the curve only nears full scale (8x a
// full-scale sample: 32,433)
static int16_t Gained (int nSample, int nGain)
{
	const int v = nSample * nGain, a = v < 0 ? -v : v;
	if (a <= RMSOUND_KNEE)
	{
		return (int16_t) v;
	}
	const s64 d = a - RMSOUND_KNEE, R = 32767 - RMSOUND_KNEE;
	const int y = RMSOUND_KNEE + (int) (R * d / (d + R));
	return (int16_t) (v < 0 ? -y : y);
}

void CRMSound::SetTone (unsigned nMs)
{
	m_nToneUntil = CTimer::GetClockTicks64 () + (u64) nMs * 1000;
}

void CRMSound::PushFrame (const int16_t *pIn, int n, unsigned nOutFrames, unsigned nChannels)
{
	if (m_pDevice == 0)
	{
		return;
	}
	unsigned nQueued = m_pDevice->GetQueueFramesAvail ();
	// after a menu, a load: anything that kept the machine from running for four fifths of the queue's time (40 ms
	// for the default 50)
	const u64 nNow = CTimer::GetClockTicks64 ();
	const boolean bResume = nNow - m_nPushTime > (u64) m_nTarget * 1000000 / RMSOUND_HZ * 4 / 5;
	m_nPushTime = nNow;
	if (bResume)
	{
		// start at the target with silence, not from an empty queue the servo takes seconds to fill
		static const int16_t s_Zero[2 * 256] = {0};
		while (nQueued + nOutFrames < m_nTarget)
		{
			const unsigned k =   m_nTarget - nOutFrames - nQueued > 256 ? 256
					   : m_nTarget - nOutFrames - nQueued;
			m_pDevice->Write (s_Zero, k * 2 * sizeof (int16_t));
			nQueued += k;
		}
		m_nQueueAvg = 64 * (int) nQueued;
	}
	else if (nQueued == 0)
	{
		m_nUnderruns++;		// the queue ran dry while the machine ran
	}

	// The servo: towards m_nTarget frames queued, by up to 1 %. The queue drops by a whole DMA
	// chunk at a time, so its level is averaged over about a second (64 frames) and corrected slowly;
	// reacting to each reading swung the pitch by 2 % from one frame to the next.
	m_nQueueAvg += (int) nQueued - m_nQueueAvg / 64;
	int nOut = (int) nOutFrames + ((int) m_nTarget - m_nQueueAvg / 64) / 256;
	const int nMax = (int) nOutFrames * 101 / 100, nMin = (int) nOutFrames * 99 / 100;
	nOut = nOut > nMax ? nMax : nOut < nMin ? nMin : nOut;
	m_nStretch = nOut - (int) nOutFrames;
	m_nStretchMin = m_nStretch < m_nStretchMin ? m_nStretch : m_nStretchMin;
	m_nStretchMax = m_nStretch > m_nStretchMax ? m_nStretch : m_nStretchMax;
	const int nIn = n * (nChannels == 2 ? 2 : 1);
	for (int i = 0; pIn != 0 && i < nIn; i++)
	{
		const int a = pIn[i] < 0 ? -pIn[i] : pIn[i];
		if (a > m_nPeak)
		{
			m_nPeak = a;
		}
	}
	static int16_t s_Out[2 * 2048];
	if (nNow < m_nToneUntil)
	{
		// the test tone, straight to the queue
		for (int i = 0; i < (int) nOutFrames && i < 2048; i++)
		{
			const int nPhase = (int) (m_nTonePhase++ % (RMSOUND_HZ / 440));
			const int v = nPhase < RMSOUND_HZ / 880 ? 8000 : -8000;
			s_Out[2 * i] = s_Out[2 * i + 1] = (int16_t) v;
		}
		m_pDevice->Write (s_Out, nOutFrames * 2 * sizeof (int16_t));
		return;
	}
	if (n <= 0 || pIn == 0)
	{
		return;
	}

	// this frame's samples stretched to nOut, linear between neighbours: mono to both sides, or
	// each side of stereo frames
	if (nOut > 2048)
	{
		nOut = 2048;
	}
	for (int i = 0; i < nOut; i++)
	{
		const u32 nPos = (u32) ((u64) i * (n - 1) * 65536 / (nOut > 1 ? nOut - 1 : 1));
		const int i0 = nPos >> 16, i1 = i0 + 1 < n ? i0 + 1 : i0;
		const int f = nPos & 0xFFFF;
		if (nChannels == 2)
		{
			s_Out[2 * i] = (int16_t) ((pIn[2 * i0] * (65536 - f) + pIn[2 * i1] * f) >> 16);
			s_Out[2 * i + 1] = (int16_t) ((pIn[2 * i0 + 1] * (65536 - f) + pIn[2 * i1 + 1] * f) >> 16);
			if (m_bMono)	// AUDIO CHANNELS' MONO: the two sides averaged into both
			{
				s_Out[2 * i] = s_Out[2 * i + 1] = (int16_t) ((s_Out[2 * i] + s_Out[2 * i + 1]) / 2);
			}
		}
		else
		{
			const int16_t v = (int16_t) ((pIn[i0] * (65536 - f) + pIn[i1] * f) >> 16);
			s_Out[2 * i] = s_Out[2 * i + 1] = v;
		}
	}
	if (m_nGain > 1)		// SetGain's, then the loudest sent
	{
		for (int i = 0; i < 2 * nOut; i++)
		{
			s_Out[i] = Gained (s_Out[i], (int) m_nGain);
		}
	}
	for (int i = 0; i < 2 * nOut; i++)
	{
		const int a = s_Out[i] < 0 ? -s_Out[i] : s_Out[i];
		if (a > m_nOutPeak)
		{
			m_nOutPeak = a;
		}
		if (a > m_nOsdPeak)
		{
			m_nOsdPeak = a;
		}
	}
	m_pDevice->Write (s_Out, nOut * 2 * sizeof (int16_t));
}
