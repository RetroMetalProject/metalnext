// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jorge Gonzalez Villalonga (jnext) and the jnext contributors
// Copyright (c) 2026 David Crespo Tascón
//
// Follows jnext's code in part (https://github.com/jorgegv/jnext at 5e92871, GPL-3.0-or-later), so the whole file is
// under jnext's licence. The parts that follow jnext: the esxDOS calls'
// answers (emulator.cpp's handle_esxdos: version, drive, date, errors) and the file opening (esxdos_hostfs.cpp's open).
//
// MetalNext's esxDOS stand-in: RST 0x08's file calls answered from a folder, as jnext answers them for
// a NEX it loads directly (its core/emulator.cpp's handle_esxdos and core/esxdos_hostfs.cpp, 5e92871): the call
// is taken when the CPU is about to fetch at 0x0008 just after an RST 0x08 (the byte before the return address
// 0xCF) with the ROM in slot 0 and a function byte of 0x80 or more; it returns past that byte, 50 T-states. Calls
// not served here run NextZXOS's own esxDOS (in DivMMC), which has no SD card to read in this machine yet.
// Served: M_DOSVERSION (2.02, as jnext's stub now answers), M_GETSETDRV, M_GETDATE (the RTC's), F_OPEN, F_CLOSE,
// F_SYNC, F_READ, F_WRITE (only with writes allowed), F_SEEK, F_FGETPOS, F_FSTAT, F_STAT, F_UNLINK, F_GETCWD (ours, not
// jnext's, TX-1696 builds its files' paths from it); handles 4-11;
// errors as jnext's (esxDOS's numbers); names matched in any case, as FAT does (the PC's file system doesn't).
// Handle 2: a NEX's own file, kept open for it (its header's file_handle: nx_esxdos_nex), read-only, from where
// nexload's bank loading left it (jnext's ExtendedNexHost); F_OPEN of its own name opens it again. A handle not ours
// (a failed F_OPEN's 0xFF, say): F_CLOSE succeeds, F_READ, F_WRITE and F_SEEK fail with error 5, as jnext's older
// in-memory stub answers behind its host files (core/emulator.cpp). Any other call up
// to 0xB1 is refused with error 2 (esx_enonsense), as jnext refuses them for a NEX it loads: NextZXOS's own esxDOS
// has no card behind it in quick mode ("Drive C: not found"). Folders, as jnext 1.5.21's
// core/esxdos_hostfs.cpp serves them: F_OPENDIR, F_READDIR, F_TELLDIR, F_SEEKDIR, F_REWINDDIR, F_CHDIR, F_CLOSE of a folder's
// handle (0x84-0x87), 8.3 names numbered as jnext's (names matched by them too). Streaming:
// DISK_FILEMAP for any file open here, the files quick mode's card 0 (nx_sd), DISK_STRMSTART, DISK_STRMEND. Not yet: F_MKDIR,
// F_RMDIR, renames, times in F_STAT; F_GETCWD keeps long names (NextZXOS gives 8.3 ones). RaspMetal: a fetch at 0x0000 with the ROM in slot 0, or the program's
// NR 0x02 reset, marks the program gone back to NextZXOS (nx_esxdos_left), for the platform to stop the game.
#include "nx.h"
#include "z80emu/z80emu.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>

enum { E_OK = 0, E_NOENT = 5, E_IO = 6, E_INVAL = 7, E_ACCES = 8, E_NFILE = 12, E_BADF = 13, E_NOTDIR = 17, E_EXIST = 18,
       E_NOSYS = 20, E_RDONLY = 24 };

#define FIRST_HANDLE	4
#define HANDLES		8
#define NEX_HANDLE	2		// nx_nex.c's HANDLE, jnext's ExtendedNexHost::kHandle

typedef struct { FILE *f; bool writable; uint32_t pos; char path[512]; uint32_t map_next; } nx_esx_file_t;	// its
						// host path and DISK_FILEMAP's next block
static nx_esx_file_t s_File[HANDLES];
static nx_esx_file_t s_NexFile;		// handle 2, while s_NexPath names the NEX
static char s_NexPath[512];
static char s_Root[160];			// the folder served, "" for none (the stand-in off)
static char s_Cwd[128];				// the current folder under it, "" the root itself
static bool s_Writable;
static bool (*s_Guard) (const char *path);	// false for a file no program may write or remove
static bool s_Left;				// the program went back to NextZXOS (cleared by nx_esxdos_root)
static void DirsClose (void);			// the folders' handles, all closed (below)
static void CardClose (void);			// the card and its regions, closed (below)

void nx_esxdos_root (const char *folder, bool writable)
{
	for (int i = 0; i < HANDLES; i++)
	{
		if (s_File[i].f != NULL)
		{
			fclose (s_File[i].f);
			s_File[i].f = NULL;
		}
	}
	nx_esxdos_nex (NULL, 0);
	snprintf (s_Root, sizeof s_Root, "%s", folder != NULL ? folder : "");
	s_Writable = writable;
	s_Cwd[0] = '\0';
	s_Left = false;
	DirsClose ();
	CardClose ();
}

bool nx_esxdos_left (void)	{ return s_Left; }
void nx_esxdos_leave (void)	{ if (s_Root[0] != '\0') s_Left = true; }

void nx_esxdos_cwd (const char *folder)
{
	snprintf (s_Cwd, sizeof s_Cwd, "%s", folder != NULL ? folder : "");
}

void nx_esxdos_guard (bool (*writable) (const char *path))
{
	s_Guard = writable;
}

static uint8_t Peek (uint16_t a)		{ return nx.rd[a >> 13][a & 0x1FFF]; }
static void Poke (uint16_t a, uint8_t v)	{ nx.wr[a >> 13][a & 0x1FFF] = v; }

// The guest's filespec at addr as a path under the root: '/' or '\' between names, no "..", no drive letters;
// 0 or an error
static uint8_t Resolve (uint16_t addr, char *out, size_t n)
{
	char name[128];
	size_t k = 0;
	for (; k < sizeof name - 1; k++)
	{
		const char c = (char) Peek ((uint16_t) (addr + k));
		if (c == '\0') break;
		name[k] = c == '\\' ? '/' : c;
	}
	name[k] = '\0';
	const char *p = name;
	bool absolute = false;
	if (p[0] != '\0' && p[1] == ':') p += 2, absolute = true;	// "C:" and the like: the one drive
	absolute |= *p == '/';
	while (*p == '/') p++;
	if (*p == '\0' || strstr (p, "..") != NULL)
	{
		return E_NOENT;
	}
	if (absolute || s_Cwd[0] == '\0')			// a name alone is in the current folder
	{
		snprintf (out, n, "%s/%s", s_Root, p);
	}
	else
	{
		snprintf (out, n, "%s/%s/%s", s_Root, s_Cwd, p);
	}
	return E_OK;
}

// ---- 8.3 names and a folder's listing: jnext 1.5.21's core/esxdos_hostfs.cpp (f93a952ee):
// short_name_char_ok, fits_8_3, short_name, list_host_dir (its alias table not kept: each listing numbers its ~N afresh
// in the sorted order, as jnext's first listing does), resolve's component match

static bool CharOk (char c)				// short_name_char_ok: FAT's 8.3 characters beyond A-Z and 0-9
{
	return isalnum ((unsigned char) c) || (c != '\0' && strchr ("$%'-_@~`!(){}^#&", c) != NULL);
}

static bool Fits83 (const char *name)			// fits_8_3: already an 8.3 name, no ~N needed
{
	const size_t len = strlen (name);
	if (len == 0 || len > 12) return false;
	const char *dot = strrchr (name, '.');
	const size_t base = dot != NULL ? (size_t) (dot - name) : len, ext = dot != NULL ? len - base - 1 : 0;
	if (base == 0 || base > 8 || ext > 3) return false;
	for (size_t i = 0; i < len; i++) if (i != base && !CharOk (name[i])) return false;
	return true;
}

static void ShortName (const char *name, unsigned ordinal, char out[13])	// short_name: upper case, ~ordinal (>= 1)
{
	if (strcmp (name, ".") == 0 || strcmp (name, "..") == 0)
	{
		snprintf (out, 13, "%s", name);
		return;
	}
	while (*name == '.') name++;			// FAT's basis name drops leading periods (jnext's GH #301)
	const char *dot = strrchr (name, '.');
	const size_t base_len = dot != NULL ? (size_t) (dot - name) : strlen (name);
	char ext[4] = "", base[9] = "", tail[12] = "";
	size_t n = 0;
	for (const char *c = dot != NULL ? dot + 1 : ""; *c != '\0' && n < 3; c++)
	{
		if (*c == ' ' || *c == '.') continue;
		ext[n++] = CharOk (*c) ? (char) toupper ((unsigned char) *c) : '_';
	}
	ext[n] = '\0';
	if (ordinal != 0) snprintf (tail, sizeof tail, "~%u", ordinal);
	const size_t room = ordinal == 0 ? 8 : strlen (tail) >= 8 ? 1 : 8 - strlen (tail);
	n = 0;
	for (size_t i = 0; i < base_len && n < room; i++)
	{
		if (name[i] == ' ' || name[i] == '.') continue;
		base[n++] = CharOk (name[i]) ? (char) toupper ((unsigned char) name[i]) : '_';
	}
	base[n] = '\0';
	char b[16];
	if (n == 0) snprintf (b, sizeof b, ordinal == 0 ? "_" : "_%s", tail);
	else snprintf (b, sizeof b, "%s%s", base, tail);
	snprintf (out, 13, ext[0] != '\0' ? "%.8s.%s" : "%.12s", b, ext);
}

typedef struct { char *lfn; char sfn[13]; bool dir, ro; uint8_t attr; uint16_t time, date; uint32_t size; time_t mtime; }
	nx_esx_listed_t;

static int ListCmp (const void *a, const void *b)	// the host's names, byte for byte (jnext sorts them so)
{
	return strcmp (((const nx_esx_listed_t *) a)->lfn, ((const nx_esx_listed_t *) b)->lfn);
}

static void ListFree (nx_esx_listed_t *l, int n)
{
	for (int i = 0; i < n; i++) free (l[i].lfn);
	free (l);
}

// list_host_dir: dir's files and folders (not "." and ".."; with types, each stat'd and anything else left out), sorted,
// each with its 8.3 name: its own if it is one, else the lowest free ~N in that order. The count, or -1
static int List (const char *dir, nx_esx_listed_t **out, bool types)
{
	*out = NULL;
	DIR *d = opendir (dir[0] != '\0' ? dir : "/");
	if (d == NULL) return -1;
	int n = 0, cap = 0;
	nx_esx_listed_t *l = NULL;
	for (struct dirent *e; (e = readdir (d)) != NULL; )
	{
		if (strcmp (e->d_name, ".") == 0 || strcmp (e->d_name, "..") == 0) continue;
		nx_esx_listed_t it = {0};
		if (types)
		{
			char path[512];
			struct stat st;
			snprintf (path, sizeof path, "%s/%s", dir, e->d_name);
			if (stat (path, &st) != 0 || !(S_ISDIR (st.st_mode) || S_ISREG (st.st_mode))) continue;
			it.dir = S_ISDIR (st.st_mode);
			it.size = it.dir ? 0 : st.st_size > 0xFFFFFFFF ? 0xFFFFFFFFu : (uint32_t) st.st_size;
			it.mtime = st.st_mtime;
			it.ro = (st.st_mode & S_IWUSR) == 0;
		}
		if (n == cap)
		{
			cap = cap != 0 ? cap * 2 : 32;
			nx_esx_listed_t *m = (nx_esx_listed_t *) realloc (l, (size_t) cap * sizeof *l);
			if (m == NULL) break;
			l = m;
		}
		it.lfn = strdup (e->d_name);
		if (it.lfn == NULL) break;
		l[n++] = it;
	}
	closedir (d);
	if (n > 1) qsort (l, (size_t) n, sizeof *l, ListCmp);
	for (int i = 0; i < n; i++)			// the names that are 8.3 names keep them (upper case), first come
	{
		char sfn[13];
		ShortName (l[i].lfn, 0, sfn);
		bool taken = false;
		for (int j = 0; j < i && !taken; j++) taken = strcmp (l[j].sfn, sfn) == 0;
		if (Fits83 (l[i].lfn) && !taken) memcpy (l[i].sfn, sfn, sizeof sfn);
	}
	for (int i = 0; i < n; i++)			// the rest the lowest free ~N, in the sorted order
	{
		if (l[i].sfn[0] != '\0') continue;
		for (unsigned k = 1; k < 1000; k++)
		{
			char sfn[13];
			ShortName (l[i].lfn, k, sfn);
			bool taken = false;
			for (int j = 0; j < n && !taken; j++) taken = strcmp (l[j].sfn, sfn) == 0;
			if (!taken)
			{
				memcpy (l[i].sfn, sfn, sizeof sfn);
				break;
			}
		}
	}
	*out = l;
	return n;
}

// One name in dir as resolve matches it: the same bytes, else the smallest name equal in any case, else the entry whose
// 8.3 name it is; the host's spelling into name (room for n). False if none
static bool MatchName (const char *dir, char *name, size_t n)
{
	nx_esx_listed_t *l;
	const int count = List (dir, &l, false);
	int best = -1;
	for (int i = 0; i < count && best < 0; i++) if (strcmp (l[i].lfn, name) == 0) best = i;
	for (int i = 0; i < count && best < 0; i++)
	{
		if (strcasecmp (l[i].lfn, name) != 0) continue;
		int k = i;
		for (int j = i + 1; j < count; j++) if (strcasecmp (l[j].lfn, name) == 0 && strcmp (l[j].lfn, l[k].lfn) < 0) k = j;
		best = k;
	}
	for (int i = 0; i < count && best < 0; i++) if (strcasecmp (l[i].sfn, name) == 0) best = i;
	const bool found = best >= 0 && strlen (l[best].lfn) < n;
	if (found) snprintf (name, n, "%s", l[best].lfn);
	ListFree (l, count);
	return found;
}

// path's names after the root matched as FAT matches them, whatever their case (FatFs on the Pi already does; a
// PC's file system doesn't), or by their 8.3 names (MatchName): each name looked up in its folder; false if one is
// missing. The names are rewritten in place, so path must have room for longer ones
static bool CaseMatch (char *path, size_t room)
{
	const size_t root = strlen (s_Root);
	char *p = path + root;
	while (*p == '/')
	{
		char *name = p + 1, *end = strchr (name, '/');
		char rest[512] = "";
		if (end != NULL)
		{
			snprintf (rest, sizeof rest, "%s", end);
			*end = '\0';
		}
		p[0] = '\0';
		char want[256];
		snprintf (want, sizeof want, "%s", name);
		const bool dots = strcmp (want, ".") == 0 || strcmp (want, "..") == 0;	// as they are ("./Data/00.bin":
		const bool found = dots || MatchName (path, want, sizeof want);		// ANP2's demo; the listing has neither)
		p[0] = '/';
		if (!found || (size_t) (name - path) + strlen (want) + strlen (rest) + 1 > room)
		{
			if (end != NULL) *end = '/';
			return false;
		}
		snprintf (name, room - (size_t) (name - path), "%s%s", want, rest);
		if (rest[0] == '\0') return true;
		p = name + strlen (want);
	}
	return true;
}

static FILE *OpenEither (const char *path, const char *mode, char *used, size_t n)	// as given, else in any case
{
	snprintf (used, n, "%s", path);
	// a name with '~' may be one of F_READDIR's 8.3 names (ours: FatFs's own on the Pi's card may number otherwise):
	// matched first
	if (strchr (used + strlen (s_Root), '~') != NULL && CaseMatch (used, n))
	{
		return fopen (used, mode);
	}
	FILE *f = fopen (path, mode);
	if (f == NULL && CaseMatch (used, n))
	{
		f = fopen (used, mode);
	}
	return f;
}

// ---- Folders: F_OPENDIR, F_READDIR, F_TELLDIR, F_SEEKDIR, F_REWINDDIR, F_CHDIR and F_CLOSE
// of a folder's handle, as jnext 1.5.21 serves them (core/esxdos_hostfs.cpp, the marshalling in core/emulator.cpp at
// f93a952ee; NextZXOS's answers as jnext measured them, GH #301, #457). Read-only: no F_MKDIR, F_RMDIR, F_RENAME

#define FIRST_DIR_HANDLE	0x84		// jnext's kFirstDirHandle: bit 7, as NextZXOS hands them out ($81, $82)
#define DIR_HANDLES		4

typedef struct { bool open, dots; uint8_t mode; uint32_t index; int count; nx_esx_listed_t *l; } nx_esx_dir_t;
static nx_esx_dir_t s_Dirs[DIR_HANDLES];

static void DirClose (nx_esx_dir_t *d)
{
	if (d->open) ListFree (d->l, d->count);
	memset (d, 0, sizeof *d);
}

static void DirsClose (void)
{
	for (int i = 0; i < DIR_HANDLES; i++) DirClose (&s_Dirs[i]);
}

static nx_esx_dir_t *DirOf (uint8_t handle)		// a folder's handle's slot (open or not), or NULL
{
	return handle >= FIRST_DIR_HANDLE && handle < FIRST_DIR_HANDLE + DIR_HANDLES ? &s_Dirs[handle - FIRST_DIR_HANDLE] : NULL;
}

static void DosTime (time_t t, uint16_t *date, uint16_t *time_)	// dos_timestamp: local time, 1980..2107
{
	struct tm tm;
	if (localtime_r (&t, &tm) == NULL)
	{
		*date = *time_ = 0;
		return;
	}
	int year = tm.tm_year + 1900;
	year = year < 1980 ? 1980 : year > 2107 ? 2107 : year;
	*date = (uint16_t) (((year - 1980) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
	*time_ = (uint16_t) ((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
}

// A folder's filespec at addr walked as jnext's resolve walks it: the drive dropped ("C:", "*:", "$:"), '/' or '\', "."
// skipped, ".." up (never above the root), a name's trailing dots dropped, each name by MatchName. Its host path into out
// and its part under the root, the host's spelling, into rel. 0, E_INVAL (a bad name) or E_NOTDIR (missing, above the
// root, or not a folder: NextZXOS's answer to F_CHDIR and F_OPENDIR, measured by jnext)
static uint8_t WalkDir (uint16_t addr, char *out, size_t n, char *rel, size_t rn)
{
	static char spec[256], parts[32][128];
	size_t k = 0;
	for (; k < sizeof spec - 1; k++)
	{
		const char c = (char) Peek ((uint16_t) (addr + k));
		if (c == '\0') break;
		spec[k] = c;
	}
	spec[k] = '\0';
	if (spec[0] == '\0') return E_INVAL;
	const char *s = spec;
	if (s[0] != '\0' && s[1] == ':' && (s[0] == '*' || s[0] == '$' || isalpha ((unsigned char) s[0]))) s += 2;
	const bool absolute = *s == '/' || *s == '\\';
	int np = 0;
	if (!absolute && s_Cwd[0] != '\0')			// the current folder's names first
	{
		char cwd[sizeof s_Cwd];
		snprintf (cwd, sizeof cwd, "%s", s_Cwd);
		for (char *t = strtok (cwd, "/"); t != NULL && np < 32; t = strtok (NULL, "/")) snprintf (parts[np++], sizeof parts[0], "%s", t);
	}
	while (*s != '\0')
	{
		while (*s == '/' || *s == '\\') s++;
		const char *e = s;
		while (*e != '\0' && *e != '/' && *e != '\\') e++;
		char part[128];
		const size_t len = (size_t) (e - s);
		if (len >= sizeof part) return E_INVAL;
		memcpy (part, s, len);
		part[len] = '\0';
		s = e;
		if (len == 0 || strcmp (part, ".") == 0) continue;
		if (strcmp (part, "..") == 0)
		{
			if (np == 0) return E_NOTDIR;		// above the root: a name missing there
			np--;
			continue;
		}
		size_t l = strlen (part);
		while (l > 0 && part[l - 1] == '.') part[--l] = '\0';
		if (l == 0 || strpbrk (part, ":\"<>|") != NULL) return E_INVAL;
		if (np == 32) return E_INVAL;
		snprintf (parts[np++], sizeof parts[0], "%s", part);
	}
	snprintf (out, n, "%s", s_Root);
	rel[0] = '\0';
	for (int i = 0; i < np; i++)
	{
		char name[sizeof parts[0]];
		memcpy (name, parts[i], sizeof name);
		if (!MatchName (out, name, sizeof name)) return E_NOTDIR;
		const size_t ol = strlen (out), rl = strlen (rel);
		snprintf (out + ol, n - ol, "/%s", name);
		snprintf (rel + rl, rn - rl, "%s%s", rl != 0 ? "/" : "", name);
	}
	struct stat st;
	if (np != 0 && (stat (out, &st) != 0 || !S_ISDIR (st.st_mode))) return E_NOTDIR;
	return E_OK;
}

static long FileSize (FILE *f)
{
	const long here = ftell (f);
	fseek (f, 0, SEEK_END);
	const long size = ftell (f);
	fseek (f, here, SEEK_SET);
	return size;
}

static bool SameName (const char *a, const char *b)	// the same file name (the last part), any case
{
	const char *sa = strrchr (a, '/'), *sb = strrchr (b, '/');
	return strcasecmp (sa != NULL ? sa + 1 : a, sb != NULL ? sb + 1 : b) == 0;
}

// Handle 2: the NEX's own file, read-only from pos (where nexload's bank loading left it); NULL: none
void nx_esxdos_nex (const char *path, uint32_t pos)
{
	if (s_NexFile.f != NULL)
	{
		fclose (s_NexFile.f);
		s_NexFile.f = NULL;
	}
	s_NexPath[0] = '\0';
	if (path == NULL)
	{
		return;
	}
	snprintf (s_NexPath, sizeof s_NexPath, "%s", path);
	snprintf (s_NexFile.path, sizeof s_NexFile.path, "%s", path);
	s_NexFile.f = fopen (s_NexPath, "rb");
	s_NexFile.writable = false;
	s_NexFile.pos = pos;
	s_NexFile.map_next = 0;
}

// ---- Streaming: DISK_FILEMAP for any file open here, each file a region of block
// addresses (jnext 1.5.21's HostFileStreams, GH #556: from 0x90000000, 0x800000 blocks a file, 224 files), those regions
// quick mode's card 0 behind SPI (nx_sd, read-only, ready as NextZXOS's boot leaves a card), DISK_STRMSTART and
// DISK_STRMEND as NextZXOS's steps on it (tbblue's streaming/stream.asm, the NextZXOS API: CMD18, its first token unless
// A's bit 7, CMD12); a program's own CMD17 and CMD18 on the same card (Atic Atac)

#define REGION_FIRST	0x90000000u
#define REGION_BLOCKS	0x00800000u
#define REGIONS		224

typedef struct { char path[512]; uint64_t size; bool mapped; nx_sd_disk_t disk; } nx_esx_region_t;	// mapped: the host's
						// reads (disk), else stdio
static nx_esx_region_t *s_Regions;			// REGIONS, allocated at the first
static int s_RegionN;
static bool s_Card, s_Streaming;			// our card open (closed by nx_sd when replaced); a stream begun
static FILE *s_RegionFile;				// the region read last, kept open
static int s_RegionOpen = -1;
static bool (*s_RegionOpener) (const char *path, nx_sd_disk_t *disk);

void nx_esxdos_region_opener (bool (*open) (const char *path, nx_sd_disk_t *disk))
{
	s_RegionOpener = open;
}

static bool RegionReadN (void *ctx, uint64_t sector, uint8_t *buf, unsigned count)	// the card's sectors: the files'
{
	(void) ctx;
	while (count > 0)
	{
		if (sector < REGION_FIRST) return false;
		const uint64_t r = (sector - REGION_FIRST) / REGION_BLOCKS, block = (sector - REGION_FIRST) % REGION_BLOCKS;
		if (r >= (uint64_t) s_RegionN) return false;
		const uint64_t blocks = (s_Regions[r].size + 511) / 512;
		if (block >= blocks) return false;
		unsigned n = count;				// the run within this file
		if (block + n > blocks) n = (unsigned) (blocks - block);
		const size_t want = (size_t) n * 512;
		if (s_Regions[r].mapped)			// the host's own reads (rmimage on the Pi)
		{
			const nx_sd_disk_t *d = &s_Regions[r].disk;
			bool ok = d->read_n != NULL ? d->read_n (d->ctx, block, buf, n) : true;
			for (unsigned i = 0; d->read_n == NULL && ok && i < n; i++) ok = d->read (d->ctx, block + i, buf + (size_t) i * 512);
			if (!ok) return false;
			const uint64_t end = (block + n) * 512;	// past the file's end: zeros, as through stdio (jnext's)
			if (end > s_Regions[r].size) memset (buf + (s_Regions[r].size - block * 512), 0, (size_t) (end - s_Regions[r].size));
			buf += want;
			sector += n;
			count -= n;
			continue;
		}
		if (s_RegionOpen != (int) r)
		{
			if (s_RegionFile != NULL) fclose (s_RegionFile);
			s_RegionFile = fopen (s_Regions[r].path, "rb");
			s_RegionOpen = s_RegionFile != NULL ? (int) r : -1;
			if (s_RegionFile == NULL) return false;
		}
		memset (buf, 0, want);				// the last sector padded with zeros (jnext's)
		if (fseek (s_RegionFile, (long) (block * 512), SEEK_SET) != 0) return false;
		const size_t have = fread (buf, 1, want, s_RegionFile);
		if (have < want && block * 512 + have < s_Regions[r].size) return false;
		buf += want;
		sector += n;
		count -= n;
	}
	return true;
}

static bool RegionRead (void *ctx, uint64_t sector, uint8_t *buf)	{ return RegionReadN (ctx, sector, buf, 1); }
static bool RegionWrite (void *ctx, uint64_t sector, const uint8_t *buf) { (void) ctx; (void) sector; (void) buf; return false; }

static void RegionsClosed (void *ctx)			// nx_sd closing our card (a new card in its place too)
{
	(void) ctx;
	s_Card = s_Streaming = false;
	for (int i = 0; i < s_RegionN; i++)
	{
		if (s_Regions[i].mapped && s_Regions[i].disk.close != NULL) s_Regions[i].disk.close (s_Regions[i].disk.ctx);
		s_Regions[i].mapped = false;
	}
	s_RegionN = 0;
	if (s_RegionFile != NULL) fclose (s_RegionFile);
	s_RegionFile = NULL;
	s_RegionOpen = -1;
}

static void CardClose (void)
{
	if (s_Card) nx_sd_close ();			// RegionsClosed through the disk's close
}

static int Region (const char *path, bool *full)	// path's region, made at the first DISK_FILEMAP of it; -1
{
	*full = false;
	for (int i = 0; i < s_RegionN; i++) if (strcmp (s_Regions[i].path, path) == 0) return i;
	if (s_Regions == NULL && (s_Regions = (nx_esx_region_t *) calloc (REGIONS, sizeof *s_Regions)) == NULL) return -1;
	if (s_RegionN == REGIONS) { *full = true; return -1; }
	struct stat st;
	if (stat (path, &st) != 0 || !S_ISREG (st.st_mode) || strlen (path) >= sizeof s_Regions[0].path) return -1;
	if (!s_Card)					// quick mode's card 0: ours from now on
	{
		const nx_sd_disk_t disk = {0x100000000ull, RegionRead, RegionWrite, RegionsClosed, NULL, RegionReadN};
		nx_sd_open_disk (&disk, false);
		nx_sd_ready ();
		s_Card = true;
	}
	nx_esx_region_t *g = &s_Regions[s_RegionN];
	snprintf (g->path, sizeof g->path, "%s", path);
	g->size = (uint64_t) st.st_size;
	memset (&g->disk, 0, sizeof g->disk);
	g->mapped = s_RegionOpener != NULL && s_RegionOpener (path, &g->disk) && g->disk.sectors * 512 >= g->size;
	return s_RegionN++;
}

static bool InRegion (uint32_t a)
{
	return s_Card && a >= REGION_FIRST && (a - REGION_FIRST) / REGION_BLOCKS < (uint32_t) s_RegionN;
}

static uint8_t CardCommand (uint8_t cmd, uint32_t arg)	// a command to the selected card: its R1 (0xFF none)
{
	nx_spi_write ((uint8_t) (0x40 | cmd));
	for (int i = 24; i >= 0; i -= 8) nx_spi_write ((uint8_t) (arg >> i));
	nx_spi_write (0xFF);				// the CRC (not checked in SPI mode)
	uint8_t r = 0xFF;
	for (int i = 0; i < 16 && r == 0xFF; i++) r = nx_spi_read ();
	return r;
}

static void PutStat (uint16_t at, uint32_t size)	// esx_stat: drive, device, attributes, time, date, size
{
	const uint8_t b[11] = {'*', 0x81, 0x20, 0, 0, 0, 0, (uint8_t) size, (uint8_t) (size >> 8), (uint8_t) (size >> 16),
			       (uint8_t) (size >> 24)};
	for (int i = 0; i < 11; i++) Poke ((uint16_t) (at + i), b[i]);
}

// One call: function fn, the CPU's registers in st; true when served (the registers set as it answers)
static bool Call (uint8_t fn, Z80_STATE *st)
{
	uint8_t *a = &st->registers.byte[Z80_A], *f = &st->registers.byte[Z80_F];
	uint16_t *bc = &st->registers.word[Z80_BC], *de = &st->registers.word[Z80_DE];
	uint16_t *hl = &st->registers.word[Z80_HL], *ix = &st->registers.word[Z80_IX];
#define DONE(v)	do { *a = (uint8_t) (v); *f = (uint8_t) (*f & ~1); return true; } while (0)
#define FAIL(e)	do { *a = (uint8_t) (e); *f = (uint8_t) (*f | 1); return true; } while (0)
	const uint8_t handle = *a;
	const int slot = handle - FIRST_HANDLE;
	nx_esx_file_t *fl = slot >= 0 && slot < HANDLES ? &s_File[slot]
			    : handle == NEX_HANDLE && s_NexPath[0] != '\0' ? &s_NexFile : NULL;
	const bool ours = fl != NULL;
	switch (fn)
	{
	case 0x85:						// DISK_FILEMAP: A the handle, IX the buffer, DE its entries
	{							// (jnext's GH #556)
		if (DirOf (handle) != NULL) FAIL (E_BADF);
		if (!ours) return false;			// not a handle of ours: refused (jnext's break)
		if (fl->f == NULL) FAIL (E_BADF);
		bool full;
		const int r = Region (fl->path, &full);
		if (r < 0) FAIL (full ? E_NFILE : E_IO);
		const uint32_t blocks = (uint32_t) ((s_Regions[r].size + 511) / 512), capacity = *de;
		uint32_t entries = 0;
		uint16_t q = *ix;
		while (entries < capacity && fl->map_next < blocks)	// entries of up to 65,535 blocks, from the cursor
		{
			const uint32_t n = blocks - fl->map_next > 0xFFFF ? 0xFFFF : blocks - fl->map_next;
			const uint32_t addr = REGION_FIRST + (uint32_t) r * REGION_BLOCKS + fl->map_next;
			for (int i = 0; i < 4; i++) Poke (q++, (uint8_t) (addr >> (8 * i)));
			Poke (q++, (uint8_t) n);
			Poke (q++, (uint8_t) (n >> 8));
			fl->map_next += n;
			entries++;
		}
		*de = (uint16_t) (capacity - entries);
		*hl = q;
		DONE (0x02);					// card 0, block addresses
	}
	case 0x86:						// DISK_STRMSTART: A the card flags, IXDE the address
	{
		const uint32_t addr = ((uint32_t) *ix << 16) | *de;
		if (!InRegion (addr)) return false;		// not one of ours: refused (jnext's)
		nx_spi_cs (0xFE);				// card 0 selected, CMD18 there, its R1
		if (CardCommand (18, addr) != 0x00)
		{
			nx_spi_cs (0xFF);
			FAIL (E_IO);
		}
		if (!(*a & 0x80))				// unless asked not to, the first block's token waited for
		{
			uint8_t t = 0xFF;
			for (int i = 0; i < 64 && t == 0xFF; i++) t = nx_spi_read ();
			if (t != 0xFE)
			{
				CardCommand (12, 0);
				nx_spi_cs (0xFF);
				FAIL (E_IO);
			}
		}
		s_Streaming = true;
		*bc = 0x00EB;					// B 0: SD/MMC; C the data port
		DONE (*a);
	}
	case 0x87:						// DISK_STRMEND: A the card flags
		if (!s_Streaming) return false;			// no stream: refused (jnext's)
		CardCommand (12, 0);				// the transfer stopped, then its busy and the card deselected
		for (int i = 0; i < 64 && nx_spi_read () != 0xFF; i++) {}
		nx_spi_cs (0xFF);
		s_Streaming = false;
		DONE (*a);
	case 0x88:						// M_DOSVERSION: NextZXOS 2.02, as jnext's stub
		*bc = 0x4E58;
		*de = 0x0202;
		*hl = 0x6E65;
		*a = 0;
		*f = (uint8_t) ((*f & ~1) | 0x40);
		return true;
	case 0x8E:						// M_GETDATE: BC the date, DE the time (MS-DOS's), from
	{							// the RTC; none: BC = DE = 0, carry set (jnext's stub)
		struct tm t;
		if (nx_rtc_now == NULL || !nx_rtc_now (&t))
		{
			*bc = *de = 0;
			FAIL (0);
		}
		int year = t.tm_year + 1900;
		year = year < 1980 ? 1980 : year > 2107 ? 2107 : year;
		*bc = (uint16_t) (((year - 1980) << 9) | ((t.tm_mon + 1) << 5) | t.tm_mday);
		*de = (uint16_t) ((t.tm_hour << 11) | (t.tm_min << 5) | (t.tm_sec / 2));
		DONE (0);
	}
	case 0xA8:						// RaspMetal: F_GETCWD: A the drive ('*', '$'),
	{							// or 0xFF and DE a filespec whose folder is wanted; IX the
		char dir[256];					// buffer: "C:/" and the folder with a '/' after it, as
		if (*a == 0xFF)					// NextZXOS answers ("C:/GAMES/NEXT/TX-1696/"), which our
		{						// F_OPEN takes back (Resolve)
			char spec[128];
			size_t k = 0;
			for (; k < sizeof spec - 1; k++)
			{
				const char c = (char) Peek ((uint16_t) (*de + k));
				if (c == '\0') break;
				spec[k] = c == '\\' ? '/' : c;
			}
			spec[k] = '\0';
			char *cut = strrchr (spec, '/');	// the name after the last '/' or ':' ignored
			char *colon = strrchr (spec, ':');
			if (colon != NULL && (cut == NULL || colon > cut)) cut = colon;
			if (cut != NULL) cut[1] = '\0'; else spec[0] = '\0';
			const char *p = spec;
			bool absolute = false;
			if (p[0] != '\0' && p[1] == ':') p += 2, absolute = true;
			absolute |= *p == '/';
			while (*p == '/') p++;
			if (strstr (p, "..") != NULL) FAIL (E_NOENT);
			snprintf (dir, sizeof dir, "%s%s%s", absolute ? "" : s_Cwd, !absolute && s_Cwd[0] != '\0' && *p != '\0' ? "/" : "", p);
		}
		else
		{
			snprintf (dir, sizeof dir, "%s", s_Cwd);
		}
		size_t len = strlen (dir);
		while (len > 0 && dir[len - 1] == '/') dir[--len] = '\0';
		char out[260];
		snprintf (out, sizeof out, "C:/%s%s", dir, len != 0 ? "/" : "");
		for (size_t i = 0; i <= strlen (out); i++) Poke ((uint16_t) (*ix + i), (uint8_t) out[i]);
		DONE (0);
	}
	case 0x89:						// M_GETSETDRV: one drive, C:
		if (handle == 0 || (handle & 0xF8) == (2 << 3)) DONE (2 << 3);
		FAIL (0x0B);
	case 0x9A:						// F_OPEN: A drive, IX filespec, B mode
	{
		const uint8_t mode = (uint8_t) (*bc >> 8), creat = mode & 0x0C;
		const bool want_write = mode & 0x02;
		char path[512], used[512];
		if (mode & 0x40) { *hl = 0xFFFF; FAIL (E_NOSYS); }		// a +3DOS header
		if ((mode & 0x03) == 0) { *hl = 0xFFFF; FAIL (E_INVAL); }
		if (!s_Writable && (want_write || creat != 0)) { *hl = 0xFFFF; FAIL (E_RDONLY); }
		const uint8_t e = Resolve (*ix, path, sizeof path);
		if (e != E_OK) { *hl = 0xFFFF; FAIL (e); }
		if ((want_write || creat != 0) && s_Guard != NULL && !s_Guard (path)) { *hl = 0xFFFF; FAIL (E_ACCES); }
		if (s_NexPath[0] != '\0' && !want_write && creat == 0 && SameName (path, s_NexPath))
		{
			if (s_NexFile.f != NULL) fclose (s_NexFile.f);	// the NEX's own file again: handle 2 (jnext's)
			s_NexFile.f = fopen (s_NexPath, "rb");
			s_NexFile.pos = 0;
			s_NexFile.map_next = 0;
			if (s_NexFile.f == NULL) { *hl = 0xFFFF; FAIL (E_IO); }
			DONE (NEX_HANDLE);
		}
		int free_slot = -1;
		for (int i = 0; i < HANDLES && free_slot < 0; i++) if (s_File[i].f == NULL) free_slot = i;
		if (free_slot < 0) { *hl = 0xFFFF; FAIL (E_NFILE); }
		FILE *fp = OpenEither (path, "rb", used, sizeof used);
		const bool exists = fp != NULL;
		if (exists) fclose (fp);
		if (!exists && creat == 0) { *hl = 0xFFFF; FAIL (E_NOENT); }
		if (exists && creat == 0x04) { *hl = 0xFFFF; FAIL (E_EXIST); }
		const char *how = !want_write && creat == 0 ? "rb" : creat == 0x0C || !exists ? "w+b" : "r+b";
		fp = fopen (exists ? used : path, how);
		if (fp == NULL) { *hl = 0xFFFF; FAIL (E_ACCES); }
		s_File[free_slot].f = fp;
		s_File[free_slot].writable = want_write;
		s_File[free_slot].pos = 0;
		snprintf (s_File[free_slot].path, sizeof s_File[free_slot].path, "%s", exists ? used : path);
		s_File[free_slot].map_next = 0;
		DONE (FIRST_HANDLE + free_slot);
	}
	case 0x9B:						// F_CLOSE
		if (DirOf (handle) != NULL)			// a folder's
		{
			if (!DirOf (handle)->open) FAIL (E_BADF);
			DirClose (DirOf (handle));
			DONE (0);
		}
		if (!ours) DONE (0);				// any other handle: closed, as jnext's stub answers
		if (fl->f == NULL) FAIL (E_BADF);
		fclose (fl->f);
		fl->f = NULL;
		DONE (handle == NEX_HANDLE ? handle : 0);
	case 0x9C:						// F_SYNC
		if (!ours) return false;
		if (fl->f == NULL) FAIL (E_BADF);
		fflush (fl->f);
		DONE (0);
	case 0x9D:						// F_READ: IX destination, BC count
	case 0x9E:						// F_WRITE: IX source, BC count
	{
		if (!ours) FAIL (E_NOENT);			// any other handle: error 5, as jnext's stub
		FILE *fp = fl->f;
		if (fp == NULL) { *bc = 0; FAIL (E_BADF); }
		if (fn == 0x9E && !fl->writable) { *bc = 0; FAIL (E_ACCES); }
		static uint8_t buf[65536];
		const unsigned want = *bc;
		size_t got;
		fseek (fp, (long) fl->pos, SEEK_SET);
		if (fn == 0x9D)
		{
			got = fread (buf, 1, want, fp);
			for (size_t i = 0; i < got; i++) Poke ((uint16_t) (*ix + i), buf[i]);
		}
		else
		{
			for (unsigned i = 0; i < want; i++) buf[i] = Peek ((uint16_t) (*ix + i));
			got = fwrite (buf, 1, want, fp);
			if (got != want) { *bc = 0; FAIL (E_IO); }
		}
		fl->pos += (uint32_t) got;
		*bc = *de = (uint16_t) got;
		*hl = (uint16_t) (*ix + got);
		DONE (handle);
	}
	case 0x9F:						// F_SEEK: BCDE distance, IXL whence
	case 0xA0:						// F_FGETPOS
	{
		if (!ours && fn == 0x9F) FAIL (E_NOENT);	// any other handle: F_SEEK error 5, as jnext's stub
		if (!ours) return false;
		FILE *fp = fl->f;
		if (fp == NULL) FAIL (E_BADF);
		uint32_t pos = fl->pos;
		if (fn == 0x9F)
		{
			const uint32_t d = ((uint32_t) *bc << 16) | *de, size = (uint32_t) FileSize (fp);
			switch (*ix & 0xFF)
			{
			case 0:  pos = d;						break;
			case 1:  pos += d;						break;
			case 2:  pos = d > pos ? 0 : pos - d;				break;
			default: FAIL (E_INVAL);
			}
			if (pos > size && !fl->writable) pos = size;
			fl->pos = pos;
		}
		*bc = (uint16_t) (pos >> 16);
		*de = (uint16_t) pos;
		DONE (handle);
	}
	case 0xA1:						// F_FSTAT: IX 11 bytes
		if (!ours) return false;
		if (fl->f == NULL) FAIL (E_BADF);
		PutStat (*ix, (uint32_t) FileSize (fl->f));
		DONE (handle);
	case 0xA9:						// F_CHDIR: A drive, IX the folder
	{
		char path[512], rel[sizeof s_Cwd];
		const uint8_t err = WalkDir (*ix, path, sizeof path, rel, sizeof rel);
		if (err != E_OK) FAIL (err);
		snprintf (s_Cwd, sizeof s_Cwd, "%s", rel);
		DONE (0);
	}
	case 0xA3:						// F_OPENDIR: A drive, IX the folder, B the mode, C the sort
	{							// and filter (jnext's opendir)
		const uint8_t mode = (uint8_t) (*bc >> 8), sf = (uint8_t) *bc, names = mode & 0x18;
		if (mode & 0x40) FAIL (E_NOSYS);		// +3DOS headers: a host file has none
		if ((mode & 0x80) && (sf & 0xF8)) FAIL (E_NOSYS);	// exclusions and sorting not served
		if (names != 0x00 && names != 0x10 && names != 0x18) FAIL (E_INVAL);
		char path[512], rel[sizeof s_Cwd];
		const uint8_t err = WalkDir (*ix, path, sizeof path, rel, sizeof rel);
		if (err != E_OK) FAIL (err);
		int slot = -1;
		for (int i = 0; i < DIR_HANDLES && slot < 0; i++) if (!s_Dirs[i].open) slot = i;
		if (slot < 0) FAIL (E_NFILE);
		nx_esx_listed_t *l;
		const int count = List (path, &l, true);	// taken once, here (jnext's snapshot)
		if (count < 0) FAIL (E_IO);
		for (int i = 0; i < count; i++)		// a folder, else archive (jnext's archive_of: set until an
		{						// F_CHMOD, which this stand-in doesn't serve); read-only on a
			l[i].attr = l[i].dir ? 0x10 : 0x20;	// read-only root or a read-only file; hidden for a dot first
			if (!s_Writable || (!l[i].dir && l[i].ro)) l[i].attr |= 0x01;
			if (l[i].lfn[0] == '.') l[i].attr |= 0x02;
			DosTime (l[i].mtime, &l[i].date, &l[i].time);
		}
		nx_esx_dir_t *d = &s_Dirs[slot];
		d->open = true;
		d->dots = rel[0] != '\0';			// FAT's subfolders have "." and "..", its root doesn't
		d->mode = (uint8_t) (names | (mode & 0x20));
		d->index = 0;
		d->count = count;
		d->l = l;
		*bc = (uint16_t) (*bc & 0xFF00);		// C 0: not sorted (NextZXOS's answer, GH #301)
		DONE (FIRST_DIR_HANDLE + slot);
	}
	case 0xA4:						// F_READDIR: A the handle, IX the entry, DE the wildcard
	{
		nx_esx_dir_t *d = DirOf (handle);
		if (d == NULL) return false;			// not a folder's handle: refused (jnext's break)
		if (!d->open) FAIL (E_BADF);
		if (d->mode & 0x20)				// a wildcard handle: only "*.*" (every entry, GH #301)
		{
			char w[8];
			size_t k = 0;
			for (; k < sizeof w - 1; k++)
			{
				const char c = (char) Peek ((uint16_t) (*de + k));
				if (c == '\0') break;
				w[k] = c;
			}
			w[k] = '\0';
			if (strcmp (w, "*.*") != 0) FAIL (E_NOSYS);
		}
		const uint32_t total = (uint32_t) d->count + (d->dots ? 2 : 0);
		if (d->index >= total) DONE (0);		// A 0, carry clear: no more
		const uint32_t i = d->index++;
		uint8_t attr;
		const char *lfn, *sfn;
		uint16_t t = 0, dt = 0;
		uint32_t size = 0;
		if (d->dots && i < 2)
		{
			attr = 0x10;
			lfn = sfn = i == 0 ? "." : "..";
		}
		else
		{
			const nx_esx_listed_t *e = &d->l[i - (d->dots ? 2 : 0)];
			attr = e->attr;
			lfn = e->lfn;
			sfn = e->sfn;
			t = e->time;
			dt = e->date;
			size = e->size;
		}
		uint16_t q = *ix;				// attr, the name(s) with a 0 after each, time, date, size
		Poke (q++, attr);				// (readdir.asm's showanentry, z88dk's esx_dirent)
		const char *names[2] = {(d->mode & 0x18) == 0 ? sfn : lfn, (d->mode & 0x18) == 0x18 ? sfn : NULL};
		for (int m = 0; m < 2; m++)
		{
			if (names[m] == NULL) continue;
			const size_t len = strlen (names[m]) < 260 ? strlen (names[m]) : 260;
			for (size_t c = 0; c < len; c++) Poke (q++, (uint8_t) names[m][c]);
			Poke (q++, 0);
		}
		Poke (q++, (uint8_t) t);
		Poke (q++, (uint8_t) (t >> 8));
		Poke (q++, (uint8_t) dt);
		Poke (q++, (uint8_t) (dt >> 8));
		for (int b = 0; b < 4; b++) Poke (q++, (uint8_t) (size >> (b * 8)));
		DONE (1);					// one entry
	}
	case 0xA5:						// F_TELLDIR: A the handle; BCDE the position
	{
		nx_esx_dir_t *d = DirOf (handle);
		if (d == NULL) return false;
		if (!d->open) FAIL (E_BADF);
		*bc = (uint16_t) (d->index >> 16);
		*de = (uint16_t) d->index;
		DONE (handle);
	}
	case 0xA6:						// F_SEEKDIR: A the handle, BCDE the position
	{
		nx_esx_dir_t *d = DirOf (handle);
		if (d == NULL) return false;
		if (!d->open) FAIL (E_BADF);
		const uint32_t pos = ((uint32_t) *bc << 16) | *de;
		if (pos > (uint32_t) d->count + (d->dots ? 2 : 0)) FAIL (E_INVAL);
		d->index = pos;
		DONE (handle);
	}
	case 0xA7:						// F_REWINDDIR: A the handle
	{
		nx_esx_dir_t *d = DirOf (handle);
		if (d == NULL) return false;
		if (!d->open) FAIL (E_BADF);
		d->index = 0;
		DONE (handle);
	}
	case 0xAC:						// F_STAT: IX filespec, DE 11 bytes
	{
		char path[512], used[512];
		const uint8_t e = Resolve (*ix, path, sizeof path);
		if (e != E_OK) FAIL (e);
		FILE *fp = OpenEither (path, "rb", used, sizeof used);
		if (fp == NULL) FAIL (E_NOENT);
		PutStat (*de, (uint32_t) FileSize (fp));
		fclose (fp);
		DONE (0);
	}
	case 0xAD:						// F_UNLINK: IX filespec
	{
		char path[512], used[512];
		if (!s_Writable) FAIL (E_RDONLY);
		const uint8_t e = Resolve (*ix, path, sizeof path);
		if (e != E_OK) FAIL (e);
		if (s_Guard != NULL && !s_Guard (path)) FAIL (E_ACCES);
		FILE *fp = OpenEither (path, "rb", used, sizeof used);
		if (fp == NULL) FAIL (E_NOENT);
		fclose (fp);
		if (remove (used) != 0) FAIL (E_ACCES);
		DONE (0);
	}
	default:
		return false;
	}
#undef DONE
#undef FAIL
}

// The fetch at 0x0008 (z80emu.c's trap, marked): served, the new PC and the T-states it took; else -1. At 0x0000:
// quick mode's program leaving for NextZXOS's restart (ROM 0's reset; it would stop on "Drive C: not found", no card behind
// it here): marked, and the fetch goes on (the platform stops the game after the frame)
int nx_esxdos_trap (Z80_STATE *st, int *pc)
{
	if (s_Root[0] == '\0' || nx.slot_page[0] != 0xFF)
	{
		return -1;
	}
	if (*pc == 0x0000)
	{
		s_Left = true;
		return -1;
	}
	const uint16_t sp = st->registers.word[Z80_SP];
	const uint16_t ret = (uint16_t) (Peek (sp) | (Peek ((uint16_t) (sp + 1)) << 8));
	const uint8_t fn = Peek (ret);
	if (Peek ((uint16_t) (ret - 1)) != 0xCF || fn < 0x80)
	{
		return -1;
	}
	if (!Call (fn, st))
	{
		if (fn > 0xB1)					// not an esxDOS hook: NextZXOS's BASIC error report
		{
			return -1;
		}
		st->registers.byte[Z80_A] = 2;			// esx_enonsense, as jnext (and NextZXOS for $80, $8A...)
		st->registers.byte[Z80_F] |= 1;
	}
	st->registers.word[Z80_SP] = (uint16_t) (sp + 2);
	*pc = (uint16_t) (ret + 1);
	return 50;
}
