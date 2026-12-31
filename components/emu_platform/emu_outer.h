/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 David Crespo Tascón */
/*
 * RaspMetal: every machine's outer screen and inner menu, MetalNext's screens made general: sections across
 * the top (the machine's lists, then FILES, SETTINGS, ABOUT), lists that browse the card a folder at a time (rmbrowse),
 * the platform's settings, the machine's ABOUT, its CONTROLS pages, all in rmlook's look with the machine's decoration.
 *
 * A machine describes itself in plain C data (emu_outer_t) and points emu_machine_t's ui at emu_outer_ui and its outer
 * at the description. The outer screen remembers each list's folder and the section in <its folder>/screens.txt; at
 * boot the last game is selected, nothing started. Its card: emu_card.cpp's on the Pi (FatFs), the
 * PC's in the drafts (EmuOuterSetCard); FILES: emu_files.cpp's File Commander (EmuOuterSetFiles).
 */
#ifndef RM_EMU_OUTER_H
#define RM_EMU_OUTER_H

#include "rmlookdeco.h"

#define EMU_OUTER_LISTS		2
#define EMU_OUTER_ABOUT		6

typedef struct { const char *key, *does; } emu_control_t;			/* a page ends with {0, 0} */
typedef struct { const char *name; const emu_control_t *rows; } emu_controls_page_t;

/* A list of the machine's files: its title across the top ("GAMES"), the files it shows, the folder it starts in */
typedef struct
{
	const char		*title;
	const char *const	*exts;			/* NULL-terminated: ".sms" */
	const char		*dir;			/* "SMS" */
	const char		*empty;			/* "No games here." */
} emu_list_t;

/* RaspMetal: a notice in big letters, each part may be 0: the heading, a line, the step to
   take (amber), a detail */
typedef struct { const char *heading, *line, *step, *detail; } emu_notice_t;

typedef struct emu_outer
{
	const char		*name;			/* the header's and the boxes' title: "MASTER SYSTEM" */
	rmlook_deco_t		deco;			/* the decoration at every band's right end */
	int			nlists;
	emu_list_t		lists[EMU_OUTER_LISTS];
	const char		*about[EMU_OUTER_ABOUT];	/* ABOUT under the name: what it is, then paragraphs (credits, the
							   licence), NULL-terminated */
	int			ncontrols;
	const emu_controls_page_t *controls;		/* CONTROLS' pages (KEYBOARD, PADS, ...) */
	const char		*title;			/* RaspMetal: the file server's tab, "Master System"; NULL: name */
	const char		*version;		/* and its ABOUT, "0.5.0 beta"; NULL: none */
	const char		*source;		/* a published app's repository, in ABOUT with the version, the
							   project and the GPL's notice as MetalNext's; NULL: none */
	const emu_notice_t	*(*missing) (void);	/* RaspMetal: what the user must put on the
							   card first (METALDORE's ROMs), as a notice shown in place of the
							   lists, no game started; NULL (or none): nothing missing. Asked as the
							   outer screen opens, when the card changes and at ENTER */
	/* RaspMetal (METALDRIVE): for a machine sharing its card folder with another app: its save states'
	   extension without the slot (three characters; NULL: ".st"), and what the names of its settings.txt, games.txt and
	   screens.txt start with (NULL: nothing) */
	const char		*state_ext;
	const char		*file_prefix;
} emu_outer_t;

#ifdef __cplusplus
extern "C" {
#endif
extern const struct emu_ui emu_outer_ui;		/* every machine's own screens but MetalNext's (step 4a) */
#ifdef __cplusplus
}
#endif

#ifdef __cplusplus

#include <map>
#include <stdbool.h>
#include <string>
#include <vector>
#include "emu_ui.h"
#include "rmbrowse.h"
#include "rmlook.h"

// The platform's (emu_kernel.cpp, as a machine with an outer description starts): the description, and the machine's
// release (its tag and line for a game, emu_machine_t's), or 0
void EmuOuterSet (const emu_outer_t *pOuter, bool (*pRelease) (const char *pPath, char Tag[8], char Info[64], bool *pMarked));
void EmuOuterSetCard (const TRMBrowseCard &rCard);				// the card (emu_card.cpp's on the Pi)
void EmuOuterSetFiles (void (*pRun) (const TEmuUIHost &rHost));		// FILES (emu_files.cpp's on the Pi)

// What the outer screen shows now (the platform fills it): the section (the lists, then FILES, SETTINGS, ABOUT), a
// list's rows, the settings' rows, the selection's line
struct TEmuOuterView
{
	int			nSection;
	// a list
	const char		*pWhere;		// "SD:/SMS/"
	const TRMLookRow	*pRows;
	int			nRows, nSel;
	int			*pTop;
	const emu_notice_t	*pNotice;		// in place of the rows: the user's files missing (emu_outer_t's missing)
	const char		*pSelLeft, *pSelRight;	// the status line: the selected entry in full, what it is
	// SETTINGS
	const TRMLookSetting	*pSettings;
	int			nSettings, nSetSel;
	const char		*pSetRight;		// what Left and Right do on the row, or the question while it differs
	bool			bSetAsk;		// pSetRight is the question (amber)
	// a machine's own (0: every machine's): a list's empty text, its footer's keys, FILES' lines, ABOUT, a question over
	// the section (drawn before rmvideo's)
	const char		*pEmpty;
	const char *const	*pListKeys;
	const char *const	*pFilesLines;
	void			(*pAbout) (const TRMLook &rLook, const TEmuUIFrame &rFrame, int nActive, void *pContext);
	void			(*pOver) (const TRMLook &rLook, const TEmuUIFrame &rFrame, void *pContext);
	void			*pContext;
	int			nAboutPage;		// ABOUT: 0 the machine's page, 1 the technical page (frame's pInfo)
};

enum { EmuOuterFiles = 100, EmuOuterInput, EmuOuterNetwork, EmuOuterSettings, EmuOuterAbout };	// NETWORK	// nSection past the lists: EmuOuterSection's

int EmuOuterSections (const emu_outer_t &rOuter);			// the lists, FILES, INPUT, NETWORK (0057), SETTINGS, ABOUT
int EmuOuterSection (const emu_outer_t &rOuter, int nSection);		// a list's index, or EmuOuterFiles...
TRMLook EmuOuterLook (const TEmuUIFrame &rFrame, const emu_outer_t &rOuter);

// The outer screen, its section from rView; rmvideo's question over it (rFrame.pKeep)
void EmuOuterDraw (const TEmuUIFrame &rFrame, const emu_outer_t &rOuter, TEmuOuterView &rView);
// The inner menu over the paused game (the platform's rows, the note under them: a question, a confirmation), rmvideo's
// question over it; pRect as emu_ui's menu
void EmuOuterMenu (const TEmuUIFrame &rFrame, const emu_outer_t &rOuter, const TEmuMenuModel &rModel, int *pRect);
// CONTROLS' page nPage
void EmuOuterControls (const TEmuUIFrame &rFrame, const emu_outer_t &rOuter, int nPage);
int EmuOuterHeader (const TRMLook &rLook, const emu_outer_t &rOuter, int nActive);	// the sections across the top

// The outer screen's controller (step 4b: MetalNext's too): emu_ui's functions over a machine's
// description, its lists (rmbrowse), the platform's settings, FILES, ABOUT. A machine with its own ways (MetalNext's
// IMAGES, its card image maker, its boot) derives from it and overrides the hooks; every other machine uses it as it is
// (emu_outer_ui, through EmuOuterSet)
class CEmuOuter
{
public:
	explicit CEmuOuter (const emu_outer_t *pOuter);
	virtual ~CEmuOuter (void) {}

	void SetRelease (bool (*pRelease) (const char *pPath, char Tag[8], char Info[64], bool *pMarked))	{ m_pRelease = pRelease; }

	// emu_ui's
	virtual int Open (const char *pLast, bool bStay, char *pStart, size_t nStart);
	void Draw (const TEmuUIFrame &rFrame);
	int Key (unsigned nKey, const TEmuUIFrame &rFrame, TEmuUIAct &rAct);
	void Menu (const TEmuUIFrame &rFrame, const TEmuMenuModel &rModel, int *pRect);
	void Progress (const TEmuUIFrame &rFrame, const emu_progress_t &rProgress);
	void Run (const TEmuUIHost &rHost);
	void Controls (const TEmuUIFrame &rFrame, int nPage);

protected:
	// the hooks, every machine's by default
	virtual const char *const *IgnoreFiles (void);			// the users' ignore files: the card's ignore.txt
	virtual const char *HiddenNote (void);				// HIDDEN's note: "SD:/ignore.txt"
	virtual std::string RememberPath (void);			// <the first list's folder>/screens.txt
	virtual std::string RememberKey (unsigned nList);		// "list0"
	virtual const char *RememberHeader (void);
	// a row: its kind (the release, or FOLDER, UP), its ink, the kind's ink; the selection's line at the right
	virtual void RowLook (unsigned nList, const std::string &rDir, const TRMBrowseRow &rRow, std::string &rKind,
			      uint32_t &rInk, uint32_t &rKindInk);
	virtual std::string Describe (unsigned nList, const std::string &rDir, const TRMBrowseRow &rRow);
	virtual const char *const *ListKeys (unsigned nList);		// a list's footer (0: the platform's)
	virtual const char *const *FilesLines (void)		{ return 0; }	// FILES' lines (0: every machine's)
	virtual bool DrawsAbout (void)				{ return false; }	// ABOUT drawn by DrawAbout
	virtual void DrawAbout (const TRMLook &rLook, const TEmuUIFrame &rFrame, int nActive)	{ (void) rLook, (void) rFrame, (void) nActive; }
	virtual void DrawOver (const TRMLook &rLook, const TEmuUIFrame &rFrame)	{ (void) rLook, (void) rFrame; }
	virtual bool KeyOver (unsigned nKey)			{ (void) nKey; return false; }	// a question over the screen took it
	virtual bool ListKey (unsigned nKey, unsigned nList)	{ (void) nKey, (void) nList; return false; }	// a list's own key
	virtual bool StartCheck (const std::string &rPath)	{ (void) rPath; return true; }	// false: m_Note says why not

	// for the hooks and a machine's Open
	void ReadIgnore (void);
	void Read (unsigned nList, const std::string &rSelect = std::string ());
	bool Exists (const std::string &rPath) const;
	bool Listable (const std::string &rDir) const;
	void Remember (void);
	void Recall (void);
	int Start (const std::string &rPath, char *pStart, size_t nStart);	// EmuUIStart, the path given, remembered
	int Sections (void) const				{ return EmuOuterSections (*m_pOuter); }
	int SectionKind (void) const				{ return EmuOuterSection (*m_pOuter, m_nSection); }

	const emu_outer_t	*m_pOuter;
	std::vector<CRMBrowseList> m_Lists;
	CRMBrowseIgnore		m_Ignore;
	int			m_nSection, m_nSetSel;		// m_nSetSel: SETTINGS' row, pSettings' index
	bool			m_bAskExit;			// Esc at the top asked "ESC again: exit to the launcher"
	int			m_nAboutPage = 0;		// ABOUT's page: Enter switches
	bool			m_bRecalled;			// the remembered file read: its section stands at boot
	std::string		m_Note;				// the lists' line (amber), until the next key

private:
	static void AboutStub (const TRMLook &rLook, const TEmuUIFrame &rFrame, int nActive, void *pContext);
	static void OverStub (const TRMLook &rLook, const TEmuUIFrame &rFrame, void *pContext);
	void InputApp (const TEmuUIFrame &rFrame);		// INPUT's model: the machine's own rows
	struct TRelease { std::string Tag, Info; bool bMarked; };
	const TRelease &Release (const std::string &rPath);

	bool (*m_pRelease) (const char *pPath, char Tag[8], char Info[64], bool *pMarked);
	std::map<std::string, TRelease> m_Releases;		// a game's release, read once (its header)
	bool			m_bManyRows = false;		// the list shown is too long for its games' headers to be read
	unsigned		m_nCardSeen = 0;		// the frame's nCardChanges when the lists were last marked unread
	std::vector<TRMLookSetting> m_InputApp;			// INPUT's own rows, the model points into it
	const emu_notice_t	*Missing (void) const	{ return m_pOuter->missing != 0 ? m_pOuter->missing () : 0; }
	const emu_notice_t	*m_pMissing = 0;		// emu_outer_t's missing, as last asked
};

TRMBrowseCard EmuOuterCard (void);					// the card EmuOuterSetCard set

#endif

#endif
