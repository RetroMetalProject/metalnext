// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmhttps: HTTPS downloads on Circle with Mbed TLS 3.6 (third_party/mbedtls, configured by rmtls_config.h).
// A GET follows redirects (a GitHub release file answers 302 with a signed address on another host) and hands the
// body to a sink as it arrives, never held whole. Every socket call has a timeout, the server's chain is checked
// against the roots given, and each step's time goes into a one-line report. One download at a time per object;
// call Get () from a task of its own (it blocks), and read the progress from any other task.
//
// An app builds with COMPONENTS += rmhttps, OBJS += rmhttps.o, and includes mk/mbedtls.mk after Circle's Rules.mk,
// linking $(MBEDTLS_LIB).
#ifndef RM_RMHTTPS_H
#define RM_RMHTTPS_H

#include <circle/net/netsubsystem.h>
#include <circle/net/socket.h>
#include <circle/string.h>
#include <circle/types.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

class CRMHTTPS
{
public:
	// The body's bytes as they arrive; FALSE stops the download
	typedef boolean TSink (const u8 *pData, unsigned nLength, void *pParam);

	CRMHTTPS (CNetSubSystem *pNet);
	~CRMHTTPS (void);

	// Trusts the roots in pDir (.pem, .crt, .der, read by their full paths); returns how many, or < 0
	int LoadRoots (const char *pDir);

	// Trusts the roots built in (rmroots.h: ISRG Root X1, USERTrust ECC); returns how many
	int LoadBuiltinRoots (void);

	// Mbed TLS's debug lines into the log from this level up: 0 none, 1 errors, 2 the handshake's steps, 3 more
	void SetDebug (int nLevel);

	// Seconds without a byte from the server before the download is given up (20 by default)
	void SetTimeout (unsigned nSeconds)		{ m_nTimeoutMs = nSeconds * 1000; }

	// GET pURL (https://, or http:// on the home network), the body to pSink; TRUE if it all arrived (its length as
	// announced)
	boolean Get (const char *pURL, TSink *pSink, void *pParam);

	// While Get runs, from any task
	const char *GetStep (void) const		{ return m_pStep; }	// "dns", "tcp", "tls", "head", "body", "done"
	u64 GetBytes (void) const			{ return m_nBytes; }
	s64 GetExpected (void) const			{ return m_nExpected; }	// -1: not announced

	// After Get: what happened, one line of key=value words (each hop's host, status and times; the body's size and
	// speed; the protocol and cipher; on failure the step and Mbed TLS's code)
	const char *GetReport (void) const		{ return m_Report; }

private:
	boolean Seed (void);
	int Connect (const char *pHost, const char *pPort, boolean bTLS);	// 0 or an error (the report says which)
	void Disconnect (void);
	int ReadSome (u8 *pBuffer, unsigned nLength);		// > 0, 0 at the end, < 0 an error
	boolean WriteAll (const void *pData, unsigned nLength);
	void Append (const char *pFormat, ...);
	void AppendError (const char *pStep, int nError);

	static int BioSend (void *pContext, const unsigned char *pBuffer, size_t nLength);
	static int BioRecv (void *pContext, unsigned char *pBuffer, size_t nLength);
	static void Debug (void *pContext, int nLevel, const char *pFile, int nLine, const char *pMessage);

private:
	CNetSubSystem *m_pNet;
	unsigned m_nTimeoutMs;
	boolean m_bSeeded;
	int m_nRoots;

	mbedtls_entropy_context m_Entropy;
	mbedtls_ctr_drbg_context m_DRBG;
	mbedtls_x509_crt m_Roots;
	mbedtls_ssl_config m_Config;
	mbedtls_ssl_context m_SSL;
	boolean m_bSSL;

	CSocket *m_pSocket;
	u8 m_Rx[FRAME_BUFFER_SIZE];		// CSocket::Receive wants a whole frame's room
	unsigned m_nRxValid;
	unsigned m_nRxUsed;

	const char *volatile m_pStep;
	volatile u64 m_nBytes;
	volatile s64 m_nExpected;
	CString m_Report;
};

#endif
