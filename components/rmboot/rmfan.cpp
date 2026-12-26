// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmfan: see rmfan.h.
#include "rmfan.h"

#if RASPPI >= 5

#include <circle/bcmpropertytags.h>
#include <circle/gpiopin.h>
#include <circle/logger.h>
#include <circle/sched/scheduler.h>
#include <circle/sched/task.h>
#include <circle/string.h>
#include <circle/util.h>

#include "rmlink.h"

static const char From[] = "rmfan";

#define FAN_PIN		45		// the RP1's, the fan connector's PWM line: low turns the fan on
#define FAN_ON_MC	65000		// millidegrees
#define FAN_OFF_MC	55000
#define FAN_CHECK_MS	2000

class CRMFanTask : public CTask
{
public:
	enum TMode { ModeAuto, ModeOn, ModeOff };

	CRMFanTask (void)
	:	m_Pin (FAN_PIN, GPIOModeOutput),
		m_Mode (ModeAuto),
		m_bOn (FALSE),
		m_nTemperature (0),
		m_bRegistered (FALSE)
	{
		m_Pin.Write (HIGH);			// off until the first reading
		SetName ("rmfan");
	}

	void Run (void) override
	{
		while (1)
		{
			if (!m_bRegistered && CRMLink::Get () != 0)
			{
				m_bRegistered = CRMLink::Get ()->Register ("fan", CmdFan, this,
					"fan [on|off|auto]: the Pi 5's fan, on from 65 C, off at 55 (rmfan), this boot");
			}
			Check ();
			CScheduler::Get ()->MsSleep (FAN_CHECK_MS);
		}
	}

	boolean IsOn (void) const	{ return m_bOn; }

private:
	void Check (void)
	{
		CBcmPropertyTags Tags;
		TPropertyTagTemperature Temperature;
		Temperature.nTemperatureId = TEMPERATURE_ID;
		if (Tags.GetTag (PROPTAG_GET_TEMPERATURE, &Temperature, sizeof Temperature, 4))
		{
			m_nTemperature = Temperature.nValue;
		}
		boolean bOn = m_bOn;
		if (m_Mode != ModeAuto)
		{
			bOn = m_Mode == ModeOn;
		}
		else if (m_nTemperature >= FAN_ON_MC)
		{
			bOn = TRUE;
		}
		else if (m_nTemperature != 0 && m_nTemperature <= FAN_OFF_MC)
		{
			bOn = FALSE;
		}
		if (bOn != m_bOn)
		{
			CLogger::Get ()->Write (From, LogNotice, "fan %s at %u.%u C", bOn ? "on" : "off", m_nTemperature / 1000,
						m_nTemperature % 1000 / 100);
		}
		m_bOn = bOn;
		m_Pin.Write (bOn ? LOW : HIGH);
	}

	static boolean CmdFan (int argc, char **argv, CString *pReply, void *pParam)
	{
		CRMFanTask *pThis = (CRMFanTask *) pParam;
		if (argc == 2)
		{
			if (strcmp (argv[1], "on") == 0)		pThis->m_Mode = ModeOn;
			else if (strcmp (argv[1], "off") == 0)		pThis->m_Mode = ModeOff;
			else if (strcmp (argv[1], "auto") == 0)		pThis->m_Mode = ModeAuto;
			else
			{
				*pReply = "usage: fan [on|off|auto]";
				return FALSE;
			}
			pThis->Check ();
		}
		static const char *const Modes[] = {"auto", "on", "off"};
		pReply->Format ("fan=%s mode=%s temp_mc=%u on_at=%u off_at=%u", pThis->m_bOn ? "on" : "off",
				Modes[pThis->m_Mode], pThis->m_nTemperature, FAN_ON_MC / 1000, FAN_OFF_MC / 1000);
		return TRUE;
	}

private:
	CGPIOPin	m_Pin;
	TMode		m_Mode;
	boolean		m_bOn;
	unsigned	m_nTemperature;
	boolean		m_bRegistered;
};

static CRMFanTask *s_pTask = 0;

void CRMFan::Start (void)
{
	if (s_pTask == 0)
	{
		s_pTask = new CRMFanTask;
	}
}

boolean CRMFan::IsOn (void)
{
	return s_pTask != 0 && s_pTask->IsOn ();
}

#else

void CRMFan::Start (void)
{
}

boolean CRMFan::IsOn (void)
{
	return FALSE;
}

#endif
