/* The POSIX functions gyr uses that the UCRT lacks, over the Win32 API, for
 * gyr built with MSVC (src/win32/msvc.h). Built only in that build. */
#include <windows.h>

#include <dirent.h>
#include <ftw.h>
#include <poll.h>
#include <psapi.h>
#include <dbghelp.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <termios.h>
#include <sys/wait.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int gyr_stat(const char *path, struct stat *st)
{
	char buf[MAX_PATH * 4];
	size_t n = strlen(path);
	if (n == 0 || n >= sizeof buf - 1)
		return (stat)(path, st);
	memcpy(buf, path, n + 1);
	size_t root = n >= 2 && buf[1] == ':' ? 3 : 1;
	while (n > root && (buf[n - 1] == '/' || buf[n - 1] == '\\'))
		buf[--n] = 0;
	if (n == 2 && buf[1] == ':') {
		buf[2] = '/';
		buf[3] = 0;
	}
	return (stat)(buf, st);
}

/* UCRT stat loses subsecond saves. FILETIME counts 100 ns ticks. */
long gyr_mtime_nsec(const char *path)
{
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExA(path, GetFileExInfoStandard, &data))
		return 0;
	FILETIME t = data.ftLastWriteTime;
	uint64_t ticks = ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime;
	return (long)((ticks % 10000000) * 100);
}

int gyr_rename(const char *from, const char *to)
{
	if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
		return 0;
	DWORD e = GetLastError();
	errno = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? ENOENT
		: e == ERROR_ACCESS_DENIED ? EACCES : EIO;
	return -1;
}

/* A read-only file (git makes its objects so) goes as on POSIX, where only
 * the directory's permission counts: the attribute cleared, then deleted. */
int gyr_remove(const char *path)
{
	DWORD a = GetFileAttributesA(path);
	if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
		return _rmdir(path);
	if (_unlink(path) == 0)
		return 0;
	if (errno != EACCES || a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_READONLY))
		return -1;
	if (!SetFileAttributesA(path, a & ~(DWORD)FILE_ATTRIBUTE_READONLY)) {
		errno = EACCES;
		return -1;
	}
	if (_unlink(path) == 0)
		return 0;
	int e = errno;
	SetFileAttributesA(path, a);
	errno = e;
	return -1;
}

/* A crash of gyr itself: its exception, and the stack by dbghelp with the
 * names the PDB has (gyr built with /Zi), on stderr. */
static LONG WINAPI on_crash(EXCEPTION_POINTERS *x)
{
	CONTEXT c = *x->ContextRecord;
	HANDLE proc = GetCurrentProcess(), thr = GetCurrentThread();
	fprintf(stderr, "gyr: internal error: exception 0x%08lx\n", x->ExceptionRecord->ExceptionCode);
	SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
	int sym = SymInitialize(proc, NULL, TRUE);
	STACKFRAME64 f;
	memset(&f, 0, sizeof f);
	f.AddrPC.Offset = c.Rip;
	f.AddrPC.Mode = AddrModeFlat;
	f.AddrFrame.Offset = c.Rbp;
	f.AddrFrame.Mode = AddrModeFlat;
	f.AddrStack.Offset = c.Rsp;
	f.AddrStack.Mode = AddrModeFlat;
	for (int i = 0; i < 32 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thr, &f, &c, NULL,
					      SymFunctionTableAccess64, SymGetModuleBase64, NULL); i++) {
		char buf[sizeof(SYMBOL_INFO) + 256];
		SYMBOL_INFO *s = (SYMBOL_INFO *)buf;
		memset(buf, 0, sizeof buf);
		s->SizeOfStruct = sizeof(SYMBOL_INFO);
		s->MaxNameLen = 255;
		DWORD64 off = 0;
		DWORD loff = 0;
		IMAGEHLP_LINE64 line;
		memset(&line, 0, sizeof line);
		line.SizeOfStruct = sizeof line;
		if (sym && SymFromAddr(proc, f.AddrPC.Offset, &off, s)) {
			if (SymGetLineFromAddr64(proc, f.AddrPC.Offset, &loff, &line))
				fprintf(stderr, "  %s+0x%llx  %s:%lu\n", s->Name, (unsigned long long)off, line.FileName,
					line.LineNumber);
			else
				fprintf(stderr, "  %s+0x%llx\n", s->Name, (unsigned long long)off);
		} else {
			fprintf(stderr, "  0x%llx\n", (unsigned long long)f.AddrPC.Offset);
		}
	}
	fflush(stderr);
	return EXCEPTION_EXECUTE_HANDLER;
}

/* $NAME as gyr spells paths: forward slashes, no trailing one (but a
 * drive's root), from what is set, else from fallback (NULL: left unset). */
static void env_path(const char *name, const char *fallback)
{
	char buf[MAX_PATH * 4];
	const char *v = getenv(name);
	if (!v || !*v)
		v = fallback;
	if (!v || !*v || strlen(v) >= sizeof buf)
		return;
	size_t n = strlen(v);
	memcpy(buf, v, n + 1);
	for (char *p = buf; *p; p++)
		if (*p == '\\')
			*p = '/';
	while (n > 3 && buf[n - 1] == '/')
		buf[--n] = 0;
	if (strcmp(buf, v) != 0 || !getenv(name))
		_putenv_s(name, buf);
}

/* What POSIX gives a process and Windows does not: $TMPDIR (where gyr
 * makes its temporary directories, else /tmp) and $HOME, from the
 * temporary directory and the profile, with forward slashes. */
/* A CRT function given a bad argument (a descriptor that is not open, say)
 * fails with errno as POSIX's does, in place of ending the program. */
static void __cdecl on_bad_param(const wchar_t *expr, const wchar_t *fn, const wchar_t *file,
				 unsigned line, uintptr_t reserved)
{
	(void)expr, (void)fn, (void)file, (void)line, (void)reserved;
}

void gyr_win32_init(void)
{
	char tmp[MAX_PATH * 4];
	SetUnhandledExceptionFilter(on_crash);
	_set_invalid_parameter_handler(on_bad_param);
	DWORD n = GetTempPathA((DWORD)sizeof tmp, tmp);
	env_path("TMPDIR", n && n < sizeof tmp ? tmp : NULL);
	env_path("HOME", getenv("USERPROFILE"));
}

/* gyr_win32_init before main, in every program that links this file (gyr,
 * its unit tests, tools/): a C initializer of the CRT's .CRT$XIU table,
 * kept by /include as nothing refers to it. stdin, stdout and stderr in
 * binary mode there too (binmode.obj sets it only for the files a program
 * opens): \n out is \n, as svd2gyr's output must be. */
static int __cdecl win32_startup(void)
{
	gyr_win32_init();
	_setmode(0, _O_BINARY);
	_setmode(1, _O_BINARY);
	_setmode(2, _O_BINARY);
	return 0;
}
#pragma section(".CRT$XIU", long, read)
__declspec(allocate(".CRT$XIU")) int(__cdecl *gyr_win32_startup)(void) = win32_startup;
#pragma comment(linker, "/include:gyr_win32_startup")

int getrusage(int who, struct rusage *ru)
{
	(void)who;
	PROCESS_MEMORY_COUNTERS pmc;
	memset(ru, 0, sizeof *ru);
	if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc))
		return -1;
	ru->ru_maxrss = (long)(pmc.PeakWorkingSetSize / 1024);
	return 0;
}

int gyr_touch_fd(int fd)
{
	HANDLE h = (HANDLE)_get_osfhandle(fd);
	if (h == INVALID_HANDLE_VALUE) {
		errno = EBADF;
		return -1;
	}
	HANDLE w = ReOpenFile(h, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
	if (w == INVALID_HANDLE_VALUE) {
		errno = EACCES;
		return -1;
	}
	FILETIME now;
	GetSystemTimeAsFileTime(&now);
	BOOL ok = SetFileTime(w, NULL, &now, &now);
	CloseHandle(w);
	if (!ok) {
		errno = EACCES;
		return -1;
	}
	return 0;
}

int fcntl(int fd, int cmd, ...)
{
	if (_get_osfhandle(fd) == -1) {
		errno = EBADF;
		return -1;
	}
	(void)cmd;
	return 0;
}

#undef fclose

#define MEMSTREAMS_MAX 16
static struct {
	FILE *f;
	char **buf;
	size_t *size;
} memstreams[MEMSTREAMS_MAX];

FILE *open_memstream(char **buf, size_t *size)
{
	int slot = -1;
	for (int i = 0; i < MEMSTREAMS_MAX && slot < 0; i++)
		if (!memstreams[i].f)
			slot = i;
	char dir[MAX_PATH], name[MAX_PATH];
	if (slot < 0 || !GetTempPathA(sizeof dir, dir) || !GetTempFileNameA(dir, "gyr", 0, name)) {
		errno = slot < 0 ? EMFILE : EIO;
		return NULL;
	}
	int fd = _open(name, _O_RDWR | _O_BINARY | _O_TRUNC | _O_TEMPORARY | _O_SHORT_LIVED);
	if (fd < 0)
		return NULL;
	FILE *f = _fdopen(fd, "w+b");
	if (!f) {
		_close(fd);
		return NULL;
	}
	memstreams[slot].f = f;
	memstreams[slot].buf = buf;
	memstreams[slot].size = size;
	*buf = NULL;
	*size = 0;
	return f;
}

int gyr_fclose(FILE *f)
{
	for (int i = 0; f && i < MEMSTREAMS_MAX; i++) {
		if (memstreams[i].f != f)
			continue;
		memstreams[i].f = NULL;
		int rc = 0;
		long n = fflush(f) == 0 ? ftell(f) : -1;
		char *b = n >= 0 ? malloc((size_t)n + 1) : NULL;
		if (!b || fseek(f, 0, SEEK_SET) != 0 || fread(b, 1, (size_t)n, f) != (size_t)n) {
			free(b);
			b = calloc(1, 1);
			n = 0;
			rc = EOF;
		}
		b[n] = 0;
		*memstreams[i].buf = b;
		*memstreams[i].size = (size_t)n;
		fclose(f);   /* _O_TEMPORARY: the file goes with it */
		return rc;
	}
	return fclose(f);
}

struct gyr_dir {
	HANDLE h;
	int first;   /* ent holds FindFirstFile's entry, not yet returned */
	WIN32_FIND_DATAA fd;
	struct dirent ent;
};

DIR *opendir(const char *path) {
	size_t n = strlen(path);
	char *pat = malloc(n + 3);
	if (!pat) {
		errno = ENOMEM;
		return NULL;
	}
	memcpy(pat, path, n);
	if (n && path[n - 1] != '/' && path[n - 1] != '\\')
		pat[n++] = '\\';
	pat[n++] = '*';
	pat[n] = 0;
	DIR *d = calloc(1, sizeof *d);
	if (!d) {
		free(pat);
		errno = ENOMEM;
		return NULL;
	}
	d->h = FindFirstFileA(pat, &d->fd);
	free(pat);
	if (d->h == INVALID_HANDLE_VALUE) {
		DWORD e = GetLastError();
		free(d);
		errno = e == ERROR_DIRECTORY ? ENOTDIR : ENOENT;
		return NULL;
	}
	d->first = 1;
	return d;
}

struct dirent *readdir(DIR *d) {
	if (!d->first && !FindNextFileA(d->h, &d->fd))
		return NULL;
	d->first = 0;
	DWORD a = d->fd.dwFileAttributes;
	d->ent.d_type = a & FILE_ATTRIBUTE_REPARSE_POINT ? DT_LNK : a & FILE_ATTRIBUTE_DIRECTORY ? DT_DIR : DT_REG;
	snprintf(d->ent.d_name, sizeof d->ent.d_name, "%s", d->fd.cFileName);
	return &d->ent;
}

int closedir(DIR *d) {
	FindClose(d->h);
	free(d);
	return 0;
}

/* As POSIX's: the canonical path of what is there (short 8.3 names and
 * links resolved, by GetFinalPathNameByHandle), with forward slashes and no
 * trailing one but a drive's root; NULL (errno ENOENT) when nothing is
 * there. */
int gyr_exe_path(char *buf, size_t cap)
{
	DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)cap);
	if (n == 0 || n >= cap)
		return -1;
	for (char *q = buf; *q; q++)
		if (*q == '\\')
			*q = '/';
	return 0;
}

static int file_id(const char *path, BY_HANDLE_FILE_INFORMATION *fi)
{
	HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
			       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return -1;
	int ok = GetFileInformationByHandle(h, fi) != 0;
	CloseHandle(h);
	return ok ? 0 : -1;
}

int gyr_is_reparse_point(const char *path)
{
	DWORD flags = GetFileAttributesA(path);
	return flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_REPARSE_POINT);
}

int gyr_same_file(const char *a, const char *b)
{
	BY_HANDLE_FILE_INFORMATION x, y;
	return file_id(a, &x) == 0 && file_id(b, &y) == 0 &&
	       x.dwVolumeSerialNumber == y.dwVolumeSerialNumber &&
	       x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
}

char *realpath(const char *path, char *resolved) {
	char full[MAX_PATH * 4], buf[MAX_PATH * 4];
	DWORD n = GetFullPathNameA(path, (DWORD)sizeof full, full, NULL);
	if (n == 0 || n >= sizeof full) {
		errno = ENAMETOOLONG;
		return NULL;
	}
	if (GetFileAttributesA(full) == INVALID_FILE_ATTRIBUTES) {
		errno = ENOENT;
		return NULL;
	}
	const char *p = full;
	HANDLE h = CreateFileA(full, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
			       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
	if (h != INVALID_HANDLE_VALUE) {
		DWORD k = GetFinalPathNameByHandleA(h, buf, (DWORD)sizeof buf, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
		CloseHandle(h);
		if (k > 0 && k < sizeof buf) {
			p = buf;
			if (!strncmp(p, "\\\\?\\UNC\\", 8)) {
				p += 6;   /* \\?\UNC\server -> \\server, below //server */
				buf[6] = '\\';
			} else if (!strncmp(p, "\\\\?\\", 4)) {
				p += 4;
			}
		}
	}
	char out[MAX_PATH * 4];
	n = (DWORD)strlen(p);
	memcpy(out, p, n + 1);
	for (char *q = out; *q; q++)
		if (*q == '\\')
			*q = '/';
	DWORD root = n >= 2 && out[1] == ':' ? 3 : 1;
	while (n > root && out[n - 1] == '/')
		out[--n] = 0;
	if (n >= 4096) {
		errno = ENAMETOOLONG;
		return NULL;
	}
	if (!resolved && !(resolved = malloc(n + 1))) {
		errno = ENOMEM;
		return NULL;
	}
	memcpy(resolved, out, n + 1);
	return resolved;
}

#undef getcwd
char *gyr_getcwd(char *buf, size_t size) {
	char *r = _getcwd(buf, (int)size);
	if (r)
		for (char *q = r; *q; q++)
			if (*q == '\\')
				*q = '/';
	return r;
}

char *mkdtemp(char *tmpl) {
	size_t n = strlen(tmpl);
	if (n < 6 || strcmp(tmpl + n - 6, "XXXXXX") != 0) {
		errno = EINVAL;
		return NULL;
	}
	static const char set[] = "abcdefghijklmnopqrstuvwxyz0123456789";
	unsigned v = (unsigned)GetTickCount() ^ ((unsigned)GetCurrentProcessId() << 16);
	for (int tries = 0; tries < 100; tries++) {
		for (size_t i = n - 6; i < n; i++) {
			v = v * 1103515245u + 12345u;
			tmpl[i] = set[(v >> 16) % (sizeof set - 1)];
		}
		if (CreateDirectoryA(tmpl, NULL))
			return tmpl;
		if (GetLastError() != ERROR_ALREADY_EXISTS) {
			errno = ENOENT;
			return NULL;
		}
	}
	errno = EEXIST;
	return NULL;
}

int mkstemp(char *tmpl)
{
	size_t n = strlen(tmpl);
	if (n < 6 || strcmp(tmpl + n - 6, "XXXXXX") != 0) {
		errno = EINVAL;
		return -1;
	}
	static const char set[] = "abcdefghijklmnopqrstuvwxyz0123456789";
	unsigned v = (unsigned)GetTickCount() ^ ((unsigned)GetCurrentProcessId() << 16);
	for (int tries = 0; tries < 100; tries++) {
		for (size_t i = n - 6; i < n; i++) {
			v = v * 1103515245u + 12345u;
			tmpl[i] = set[(v >> 16) % (sizeof set - 1)];
		}
		int fd = _open(tmpl, _O_RDWR | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
		if (fd >= 0 || errno != EEXIST)
			return fd;
	}
	return -1;
}

int setenv(const char *name, const char *value, int overwrite) {
	if (!overwrite && getenv(name))
		return 0;
	return _putenv_s(name, value) == 0 ? 0 : -1;
}

int unsetenv(const char *name) {
	return _putenv_s(name, "") == 0 ? 0 : -1;
}

int clock_gettime(clockid_t clk, struct timespec *ts) {
	if (clk == CLOCK_MONOTONIC) {
		static LARGE_INTEGER f;
		LARGE_INTEGER c;
		if (!f.QuadPart)
			QueryPerformanceFrequency(&f);
		QueryPerformanceCounter(&c);
		ts->tv_sec = (time_t)(c.QuadPart / f.QuadPart);
		ts->tv_nsec = (long)((c.QuadPart % f.QuadPart) * 1000000000 / f.QuadPart);
		return 0;
	}
	return timespec_get(ts, TIME_UTC) ? 0 : -1;
}

int nanosleep(const struct timespec *req, struct timespec *rem) {
	uint64_t ms = (uint64_t)req->tv_sec * 1000 + (uint64_t)req->tv_nsec / 1000000;
	if (!ms && req->tv_nsec)
		ms = 1;
	Sleep((DWORD)ms);
	if (rem)
		rem->tv_sec = 0, rem->tv_nsec = 0;
	return 0;
}

/* Processes gyr_spawn started, for waitpid and kill. */
#define PROCS_MAX 64
static struct {
	pid_t pid;
	HANDLE h;
	int sig;   /* the signal kill() ended it with, else 0 */
} procs[PROCS_MAX];

/* Appends s to the command line at *n, quoted as the UCRT's argv parser
 * reads it back. */
static int cmd_arg(char *cmd, size_t cap, size_t *n, const char *s)
{
	size_t k = *n;
#define PUT(c) do { if (k + 2 >= cap) return -1; cmd[k++] = (c); } while (0)
	if (k)
		PUT(' ');
	int plain = *s != 0 && !strpbrk(s, " \t\n\v\"");
	if (plain) {
		for (; *s; s++)
			PUT(*s);
	} else {
		PUT('"');
		for (;;) {
			size_t bs = 0;
			while (*s == '\\')
				s++, bs++;
			if (!*s) {
				for (size_t i = 0; i < bs * 2; i++)
					PUT('\\');
				break;
			}
			if (*s == '"') {
				for (size_t i = 0; i < bs * 2 + 1; i++)
					PUT('\\');
			} else {
				for (size_t i = 0; i < bs; i++)
					PUT('\\');
			}
			PUT(*s);
			s++;
		}
		PUT('"');
	}
#undef PUT
	cmd[k] = 0;
	*n = k;
	return 0;
}

static HANDLE std_for(int fd, DWORD own)
{
	HANDLE h = fd >= 0 ? (HANDLE)_get_osfhandle(fd) : GetStdHandle(own);
	HANDLE dup = NULL;
	if (h == INVALID_HANDLE_VALUE || !h)
		return NULL;
	if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &dup, 0, TRUE, DUPLICATE_SAME_ACCESS))
		return NULL;
	return dup;
}

pid_t gyr_spawn(const char *const *argv, int path, int fd0, int fd1, int fd2)
{
	static char cmd[32768];
	size_t n = 0;
	cmd[0] = 0;
	for (size_t i = 0; argv[i]; i++)
		if (cmd_arg(cmd, sizeof cmd, &n, argv[i]) != 0) {
			errno = E2BIG;
			return -1;
		}
	int slot = -1;
	for (int i = 0; i < PROCS_MAX && slot < 0; i++)
		if (!procs[i].h)
			slot = i;
	if (slot < 0) {
		errno = EAGAIN;
		return -1;
	}
	char exe[MAX_PATH * 4];
	const char *app = argv[0];
	if (path || !strpbrk(argv[0], "/\\")) {
		/* SearchPath tries .exe after the bare name; .cmd and .bat are
		 * what installers put on PATH too (git is git.exe, but not every
		 * tool is), and CreateProcess runs those through cmd. */
		static const char *const ext[] = {".exe", ".cmd", ".bat", ".com", NULL};
		DWORD got = 0;
		for (int i = 0; ext[i] && !got; i++) {
			got = SearchPathA(NULL, argv[0], ext[i], (DWORD)sizeof exe, exe, NULL);
			if (got >= sizeof exe)
				got = 0;
		}
		if (!got) {
			errno = ENOENT;
			return -1;
		}
		app = exe;
	}
	STARTUPINFOA si;
	PROCESS_INFORMATION pi;
	memset(&si, 0, sizeof si);
	si.cb = sizeof si;
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdInput = std_for(fd0, STD_INPUT_HANDLE);
	si.hStdOutput = std_for(fd1, STD_OUTPUT_HANDLE);
	si.hStdError = std_for(fd2, STD_ERROR_HANDLE);
	BOOL ok = CreateProcessA(app, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
	DWORD e = GetLastError();
	if (si.hStdInput)
		CloseHandle(si.hStdInput);
	if (si.hStdOutput)
		CloseHandle(si.hStdOutput);
	if (si.hStdError)
		CloseHandle(si.hStdError);
	if (!ok) {
		errno = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? ENOENT
			: e == ERROR_ACCESS_DENIED ? EACCES : ENOEXEC;
		return -1;
	}
	CloseHandle(pi.hThread);
	procs[slot].pid = (pid_t)pi.dwProcessId;
	procs[slot].h = pi.hProcess;
	procs[slot].sig = 0;
	return procs[slot].pid;
}

static int proc_slot(pid_t pid)
{
	if (pid < 0)
		pid = -pid;
	for (int i = 0; i < PROCS_MAX; i++)
		if (procs[i].h && procs[i].pid == pid)
			return i;
	return -1;
}

pid_t waitpid(pid_t pid, int *status, int flags)
{
	int i = proc_slot(pid);
	if (i < 0) {
		errno = ECHILD;
		return -1;
	}
	if (WaitForSingleObject(procs[i].h, flags & 1 ? 0 : INFINITE) != WAIT_OBJECT_0)
		return 0;
	DWORD code = 1;
	GetExitCodeProcess(procs[i].h, &code);
	CloseHandle(procs[i].h);
	procs[i].h = NULL;
	int st;
	if (procs[i].sig)
		st = 0x10000 | procs[i].sig;
	else if (code == 0xC0000005u || code == 0xC00000FDu)   /* access violation, stack overflow */
		st = 0x10000 | SIGSEGV;
	else if (code == 0xC000001Du)
		st = 0x10000 | SIGILL;
	else if (code == 0xC0000094u || code == 0xC0000095u || (code >= 0xC000008Du && code <= 0xC0000093u))
		st = 0x10000 | SIGFPE;
	else if (code == 0x80000003u || code == 0xC0000409u)   /* breakpoint, fail fast */
		st = 0x10000 | SIGABRT;
	else if (code == 0xC000013Au)   /* Ctrl+C */
		st = 0x10000 | SIGINT;
	else
		st = (int)(code & 0xff);
	if (status)
		*status = st;
	return procs[i].pid;
}

int kill(pid_t pid, int sig)
{
	int i = proc_slot(pid);
	if (i < 0) {
		errno = ESRCH;
		return -1;
	}
	if (sig == 0)
		return 0;
	if (!procs[i].sig)
		procs[i].sig = sig & 0x7f;
	TerminateProcess(procs[i].h, 128 + (unsigned)sig);
	return 0;
}

int sigaction(int sig, const struct sigaction *sa, struct sigaction *old)
{
	void (*prev)(int) = sa ? signal(sig, sa->sa_handler) : signal(sig, SIG_GET);
	if (prev == SIG_ERR) {
		errno = EINVAL;
		return -1;
	}
	if (!sa)
		signal(sig, prev);
	if (old) {
		memset(old, 0, sizeof *old);
		old->sa_handler = prev;
	}
	return 0;
}

const char *strsignal(int sig)
{
	switch (sig) {
	case SIGINT: return "Interrupt";
	case SIGILL: return "Illegal instruction";
	case SIGFPE: return "Floating point exception";
	case SIGSEGV: return "Segmentation fault";
	case SIGTERM: return "Terminated";
	case SIGABRT: return "Aborted";
	case SIGKILL: return "Killed";
	default: return "Unknown signal";
	}
}

/* 1: fd can be read without blocking (data, or the far end closed). */
static int fd_ready(int fd, short *revents)
{
	HANDLE h = (HANDLE)_get_osfhandle(fd);
	if (h == INVALID_HANDLE_VALUE) {
		*revents = POLLNVAL;
		return 1;
	}
	if (GetFileType(h) != FILE_TYPE_PIPE) {
		*revents = POLLIN;
		return 1;
	}
	DWORD avail = 0;
	if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) {
		*revents = POLLHUP;   /* broken: the writer is gone, read gives 0 */
		return 1;
	}
	if (avail) {
		*revents = POLLIN;
		return 1;
	}
	return 0;
}

int poll(struct pollfd *fds, nfds_t n, int timeout_ms)
{
	ULONGLONG until = timeout_ms < 0 ? 0 : GetTickCount64() + (ULONGLONG)timeout_ms;
	if (n == 0) {
		Sleep(timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
		return 0;
	}
	for (;;) {
		int ready = 0;
		for (nfds_t i = 0; i < n; i++) {
			fds[i].revents = 0;
			if (fds[i].fd < 0)
				continue;
			if (fd_ready(fds[i].fd, &fds[i].revents))
				ready++;
		}
		if (ready)
			return ready;
		if (timeout_ms >= 0 && GetTickCount64() >= until)
			return 0;
		Sleep(1);
	}
}

int posix_spawnp(pid_t *pid, const char *file, const posix_spawn_file_actions_t *actions,
		 const posix_spawnattr_t *attr, char *const argv[], char *const envp[])
{
	(void)file;
	(void)actions;
	(void)attr;
	(void)envp;
	pid_t p = gyr_spawn((const char *const *)argv, 1, -1, -1, -1);
	if (p < 0)
		return errno;
	*pid = p;
	return 0;
}

static int walk(char *path, size_t len, size_t cap, int level,
		int (*fn)(const char *, const struct stat *, int, struct FTW *), int flags)
{
	struct stat st;
	struct FTW f = {0, level};
	const char *slash = strrchr(path, '/');
	const char *bslash = strrchr(path, '\\');
	if (bslash > slash)
		slash = bslash;
	f.base = slash ? (int)(slash - path + 1) : 0;
	if (stat(path, &st) != 0)
		return fn(path, &st, FTW_NS, &f);
	if (!S_ISDIR(st.st_mode))
		return fn(path, &st, FTW_F, &f);
	int rc;
	if (!(flags & FTW_DEPTH) && (rc = fn(path, &st, FTW_D, &f)) != 0)
		return rc;
	DIR *d = opendir(path);
	if (!d)
		return fn(path, &st, FTW_DNR, &f);
	struct dirent *e;
	rc = 0;
	while (!rc && (e = readdir(d))) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		size_t k = strlen(e->d_name);
		if (len + 1 + k + 1 > cap)
			continue;
		path[len] = '/';
		memcpy(path + len + 1, e->d_name, k + 1);
		rc = walk(path, len + 1 + k, cap, level + 1, fn, flags);
		path[len] = 0;
	}
	closedir(d);
	if (!rc && (flags & FTW_DEPTH))
		rc = fn(path, &st, FTW_DP, &f);
	return rc;
}

int nftw(const char *path, int (*fn)(const char *, const struct stat *, int, struct FTW *), int fds,
	 int flags)
{
	(void)fds;
	char buf[4096];
	size_t n = strlen(path);
	if (n >= sizeof buf) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memcpy(buf, path, n + 1);
	return walk(buf, n, sizeof buf, 0, fn, flags);
}

/* Serial ports (termios.h, sys/ioctl.h, sys/select.h): not usable on
 * Windows yet, said by ENOSYS where a port would be set up. */
int tcgetattr(int fd, struct termios *t)
{
	(void)fd;
	memset(t, 0, sizeof *t);
	errno = ENOSYS;
	return -1;
}

int tcsetattr(int fd, int when, const struct termios *t)
{
	(void)fd, (void)when, (void)t;
	errno = ENOSYS;
	return -1;
}

int tcflush(int fd, int queue)
{
	(void)fd, (void)queue;
	errno = ENOSYS;
	return -1;
}

int tcdrain(int fd)
{
	(void)fd;
	errno = ENOSYS;
	return -1;
}

int cfsetispeed(struct termios *t, speed_t s)
{
	t->c_ispeed = s;
	return 0;
}

int cfsetospeed(struct termios *t, speed_t s)
{
	t->c_ospeed = s;
	return 0;
}

void cfmakeraw(struct termios *t)
{
	t->c_iflag = t->c_oflag = t->c_lflag = 0;
	t->c_cflag = CS8 | CREAD | CLOCAL;
}

int ioctl(int fd, unsigned long req, ...)
{
	(void)fd, (void)req;
	errno = ENOSYS;
	return -1;
}

int gyr_fd_isset(int fd, const fd_set *s)
{
	for (unsigned i = 0; i < s->count; i++)
		if (s->fds[i] == fd)
			return 1;
	return 0;
}

/* Over poll: reads of files and pipes; a descriptor to write to is ready. */
int select(int n, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *tv)
{
	(void)n;
	struct pollfd p[FD_SETSIZE];
	nfds_t k = 0;
	for (unsigned i = 0; rd && i < rd->count; i++)
		p[k].fd = rd->fds[i], p[k].events = POLLIN, p[k++].revents = 0;
	int ms = tv ? (int)(tv->tv_sec * 1000 + tv->tv_usec / 1000) : -1;
	int w = wr ? (int)wr->count : 0;
	if (ex)
		ex->count = 0;
	int r = poll(p, k, w ? 0 : ms);
	if (r < 0)
		return -1;
	if (rd) {
		rd->count = 0;
		for (nfds_t i = 0; i < k; i++)
			if (p[i].revents)
				rd->fds[rd->count++] = p[i].fd;
	}
	return (r > 0 ? r : 0) + w;
}

#undef open
#undef fopen
static const char *dev_path(const char *p)
{
	return p && !strcmp(p, "/dev/null") ? "NUL" : p;
}

int gyr_open(const char *path, int flags, ...)
{
	int mode = 0;
	if (flags & _O_CREAT) {
		va_list ap;
		va_start(ap, flags);
		mode = va_arg(ap, int);
		va_end(ap);
	}
	return _open(dev_path(path), flags, mode);
}

FILE *gyr_fopen(const char *path, const char *mode)
{
	return fopen(dev_path(path), mode);
}
