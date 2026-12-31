// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmlink: the host link over TCP, after the ESP32-P4 version's
// p4pc_link. ASCII lines: the host sends "@@CMD <id> <name> [args]", the Pi answers
// "@@ACK <id> ok|err [text]" and sends "@@EVT <name> t=<us since power-on> [key=value ...]".
//
// One host at a time, on TCP port RMLINK_TCP_PORT. Every app gets help, ping, id, info and reboot, and
// registers its own commands. Handlers and Event() run in task context only (Circle's cooperative
// scheduler, one core), never from an interrupt, so nothing here needs a lock: commands run while the
// app's main loop is inside CScheduler::Yield().
//
// Built with RMLINK_NO_CLOCK (an app that keeps its own clock, such as ZXMetalCircle), it
// starts no rmclock task and has no clock command, so neither rmclock nor rmsettings is linked.
#ifndef RM_RMLINK_H
#define RM_RMLINK_H

#include <circle/net/netsubsystem.h>
#include <circle/net/socket.h>
#include <circle/sched/task.h>
#include <circle/string.h>
#include <circle/types.h>

#define RMLINK_TCP_PORT		2626
#define RMLINK_MAX_COMMANDS	64	// Once 48: the Pi 5's MetalNext had 49, `exit` refused
#define RMLINK_MAX_ARGS		24	// with 8, `load <path>` cut a game's name
#define RMLINK_LINE_MAX		3072	// a file chunk: 2048 bytes as base64, plus the command
#define RMLINK_QUEUE_SIZE	8192	// queued event bytes; events that don't fit are dropped and counted
#define RMLINK_BUDGET_US	4000	// work per turn before the link yields back to the app
#define RMLINK_SLICE_US		2500	// time a command may need: none starts closer than this to the deadline

// Fill pReply (no '@' in it) and return TRUE for "ok", FALSE for "err". argv[0] is the command's name.
typedef boolean TRMLinkHandler (int argc, char **argv, CString *pReply, void *pParam);

class CRMLink : public CTask
{
public:
	CRMLink (CNetSubSystem *pNet, const char *pApp, const char *pVersion);
	~CRMLink (void);

	boolean Register (const char *pName, TRMLinkHandler *pHandler, void *pParam, const char *pHelp);

	// Queue "@@EVT <name> t=<us> <format...>"; sent when a host is connected
	void Event (const char *pName, const char *pFormat = 0, ...);

	// The longest the link works before it yields back to the app's loop, in microseconds
	void SetBudget (unsigned nMicroSeconds)	{ m_nBudgetUs = nMicroSeconds; }

	// A frame-paced app sets the time (CTimer::GetClockTicks64) by which the link must have handed
	// the CPU back, e.g. shortly before its next vertical sync; no command starts later than
	// RMLINK_SLICE_US before it. 0: no deadline.
	void SetDeadline (u64 nClockTicks)	{ m_nDeadline = nClockTicks; }

	// Reboot once the current command's ack has gone out (for commands such as launch and exit)
	void RequestReboot (void)		{ m_bRebootAfterReply = TRUE; }

	boolean IsConnected (void) const	{ return m_pConnection != 0; }
	unsigned GetDropped (void) const	{ return m_nDropped; }

	void Run (void) override;

	static CRMLink *Get (void)		{ return s_pThis; }

private:
	void Serve (void);
	boolean Flush (void);
	void HandleLine (char *pLine);
	boolean Send (const char *pText);

	static boolean CmdHelp (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdPing (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdId (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdInfo (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdReboot (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdCmdline (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdGpio (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdCpu (int argc, char **argv, CString *pReply, void *pParam);
	static boolean CmdBench (int argc, char **argv, CString *pReply, void *pParam);
#ifndef RMLINK_NO_CLOCK
	static boolean CmdClock (int argc, char **argv, CString *pReply, void *pParam);
#endif
	static boolean CmdLog (int argc, char **argv, CString *pReply, void *pParam);

private:
	struct TCommand
	{
		const char	*pName;
		TRMLinkHandler	*pHandler;
		void		*pParam;
		const char	*pHelp;
	};

	CNetSubSystem	*m_pNet;
	const char	*m_pApp;
	const char	*m_pVersion;

	TCommand	m_Commands[RMLINK_MAX_COMMANDS];
	unsigned	m_nCommands;

	CSocket		*m_pConnection;
	char		m_Line[RMLINK_LINE_MAX];
	unsigned	m_nLineLength;
	boolean		m_bRebootAfterReply;
	boolean		m_bHostSpoke;		// events go out only after the host's first command
	unsigned	m_nBudgetUs;
	u64		m_nDeadline;

	char		m_Queue[RMLINK_QUEUE_SIZE];	// ring buffer of whole event lines
	unsigned	m_nQueueHead;			// next byte to send
	unsigned	m_nQueueUsed;
	unsigned	m_nDropped;

	static CRMLink	*s_pThis;
};

#endif
