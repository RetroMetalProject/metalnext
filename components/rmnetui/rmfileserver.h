// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// The FILE SERVER (every app's NETWORK, rmnetui; its page and server): the
// card in a browser, served on port 80 while it is on. The page (components/rmnetui/web/, made into build/web/fsweb.h
// at build time) is the app's: its name, title and decoration (SetApp), the device's font; it lists a folder, sends and
// takes files and folders, renames, moves, deletes (folders with what is in them), previews, downloads folders as one
// ZIP, starts a game in the app (PLAY ON THE PI), over a small JSON interface:
//
//   GET  /api/info                          the app, the board, whether a PIN is asked (no PIN needed)
//   GET  /api/list?dir=&pin=                a folder's entries: name, folder, size, date, protection; the free space
//   GET  /api/state?dir=&pin=               the jobs (the TV's TRANSFERS) and the folder's signature (the live list)
//   POST /api/op  op,dir,name,to,pin        mkdir (a path), rm (a folder with its contents), count, rename, move, play
//   PUT  /api/put?path=&pin=                a file's bytes, streamed to the card beside its name as .part, then put in place
//   POST /api/up?dir=&pin=                  multipart (the plain page's form): the same, streamed
//   GET  /get/<path>?pin=[&view=1]          a file, streamed (view: with its type, for the page's previews)
//   GET  /zip?dir=&n=&n=&pin=               the entries named, folders with what is in them, as one ZIP (stored)
//   GET  /plain?dir=&pin=                   the page without a script (the forms of before)
//
// A server of our own on Circle's sockets, not Circle's CHTTPDaemon: that one gives every connection a
// 16 MB buffer and holds a whole upload in one more, and Circle's heap never reuses a block over 512 KB once freed, so
// each request lost at least 16 MB until the Pi stopped. Here every buffer fits the heap's buckets (16 KB in,
// 512 KB out per connection, at most 8 connections) and files go through in 64 KB pieces: no size limit but FAT32's.
//
// The firmware and boot files in the root are never written, renamed or removed (rmfiles' rule), nor anything in the
// root's overlays/, nor its firmware/ folder deleted or renamed; the Wi-Fi keys are never listed or read. Names are the
// card's code page (FatFs's 850) inside, UTF-8 to the browser. A change in APPS/ has the launcher read its list again.
// "Off" answers every request with a page saying so (the listener stays, until the next boot).
#ifndef RM_RMFILESERVER_H
#define RM_RMFILESERVER_H

#include <circle/net/netsubsystem.h>
#include <circle/net/socket.h>
#include <circle/sched/task.h>
#include <circle/types.h>
#include "rmlookdeco.h"

#define FILES_PORT		80
#define FILES_RECENT		10
#define FILES_TEXT		160
#define FILES_PATH		256

// What NETWORK shows and what the app does for the page (written by the server's tasks, read by the main loop)
struct TFilesStatus
{
	volatile boolean	bOpen;
	volatile boolean	bRescan;	// APPS/ changed (the launcher reads its list again; an emulator its own on nChanges)
	char			Now[FILES_TEXT];	// the job under way, or ""
	char			Recent[FILES_RECENT][FILES_TEXT];	// newest first
	unsigned		nRecent;
	unsigned		nWritten, nRead, nDeleted, nFailed;
	volatile unsigned	nChanges;	// counts every change, for the screen's redraw
	//
	char			Pin[8];		// the PIN the browser gives, shown on the TV; "" none asked
	unsigned		nPinWrong;	// wrong tries in a row (five: a pause)
	unsigned		nPinPausedUntil;	// CTimer's uptime in seconds until the next try
	volatile boolean	bPlay;		// PLAY ON THE PI: the app starts PlayPath and sets nPlayResult
	char			PlayPath[FILES_PATH];
	volatile int		nPlayResult;	// 0 asked, 1 started, -1 refused (PlayMessage says why)
	char			PlayMessage[FILES_TEXT];
};

extern TFilesStatus g_Files;

// Who serves the card: given by the app before NETWORK starts the server
struct TFilesApp
{
	const char		*pName;		// the header's: "METALNEXT"
	const char		*pTitle;	// the tab's: "MetalNext"
	const rmlook_deco_t	*pDeco;		// its decoration, or 0
	const char *const	*pPlay;		// the kinds PLAY ON THE PI starts (".nex"), NULL-terminated, or 0: none
	const char		*pVersion;	// "0.5.3 test 6", or 0
	const unsigned char	*pIcon;		// RMLOOK_DECO_ICON's for the page: a PNG, 92 x 88 (shown at half), or 0
	unsigned		nIcon;		// its bytes
};

// The listener: a task that takes each browser's connection and gives it a task of its own
class CFilesServer : public CTask
{
public:
	CFilesServer (CNetSubSystem *pNet);

	void Run (void) override;

	static void SetApp (const TFilesApp &rApp);
	static void NewPin (void);		// a PIN for this start of the server, from the time it was turned on

private:
	CNetSubSystem *m_pNet;
};

#endif
