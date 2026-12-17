#include <vector>
#include <ctime>
// Files, directories and file mappings. Guest paths (C:\Witcher3\...) are mapped to host paths by rt::hostPath.
#include <dirent.h>
#include <errno.h>
#include <strings.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <map>
#include <mutex>

#include "imports64.h"
#include "rt64.h"

using namespace rt;

namespace
{
struct File : Object
{
	int fd = -1;
	std::string path;
	bool console = false;
	bool overlapped = false;   // FILE_FLAG_OVERLAPPED: no file pointer, every read/write names its offset
	File() : Object(KFile) {}
};
struct Find : Object
{
	std::string dir, pattern;
	std::vector<std::string> names;
	size_t next = 0;
	Find() : Object(KFind) {}
};
struct Mapping : Object
{
	int fd = -1;
	uint64_t size = 0;
	bool shared = false;   // pagefile-backed: views share the memory
	Mapping() : Object(KMapping) {}
};

uint64_t toFileTime(time_t t, long ns = 0) { return ((uint64_t)t + 11644473600ull) * 10000000ull + ns / 100; }
std::string lower(std::string s) { for (auto& ch : s) ch = (char)tolower((unsigned char)ch); return s; }

// std handles: STD_INPUT -10, OUTPUT -11, ERROR -12
uint64_t stdHandle(int which)
{
	static uint64_t h[3] = {};
	static std::once_flag once;
	std::call_once(once, [] {
		for (int i = 0; i < 3; i++) { auto* f = new File(); f->fd = i; f->console = true; h[i] = newHandle(f); }
	});
	return h[which];
}

// start-up I/O statistics for the watchdog: counts, time spent, the last path
struct IoStats
{
	std::mutex mu;
	std::string lastFind, lastOpen;
	uint64_t finds = 0, opens = 0, findUs = 0, openUs = 0;
} io;
uint64_t nowUs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000; }
std::string ioStats()
{
	std::lock_guard<std::mutex> l(io.mu);
	char b[128];
	snprintf(b, sizeof b, "io: %llu finds (%llu ms), %llu opens (%llu ms); last find ", (unsigned long long)io.finds, (unsigned long long)io.findUs / 1000,
		(unsigned long long)io.opens, (unsigned long long)io.openUs / 1000);
	return b + io.lastFind + "; last open " + io.lastOpen;
}
struct IoStatsInit { IoStatsInit() { watchExtra = ioStats; } } ioStatsInit;

uint32_t attrsOf(const struct stat& st) { return S_ISDIR(st.st_mode) ? 0x10 : 0x80; }

void mkdirs(const std::string& p)
{
	struct stat st;
	if (stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return;   // one stat instead of a mkdir per component
	for (size_t i = 1; i <= p.size(); i++)
		if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0755);
}

void openFile(CPU* c, const std::string& win, uint32_t access, uint32_t disp, uint32_t attrs)
{
	uint64_t t0 = nowUs();
	if (config.skipVideos && win.size() > 4 && strcasecmp(win.c_str() + win.size() - 4, ".usm") == 0 && !(access & 0x40000000))
	{
		static std::atomic<int> n{0};
		if (n++ < 10) log("CreateFile %s: video skipped", win.c_str());
		setLastError(2); ret(c, (uint64_t)-1); return;   // ERROR_FILE_NOT_FOUND, INVALID_HANDLE_VALUE
	}
	std::string hp = hostPath(win);
	int flags = (access & 0x40000000) ? ((access & 0x80000000) ? O_RDWR : O_WRONLY) : O_RDONLY;   // GENERIC_WRITE / READ
	switch (disp)
	{
	case 1: flags |= O_CREAT | O_EXCL; break;    // CREATE_NEW
	case 2: flags |= O_CREAT | O_TRUNC; break;   // CREATE_ALWAYS
	case 3: break;                               // OPEN_EXISTING
	case 4: flags |= O_CREAT; break;             // OPEN_ALWAYS
	case 5: flags |= O_TRUNC; break;             // TRUNCATE_EXISTING
	}
	if (flags & O_CREAT) { size_t k = hp.rfind('/'); if (k != std::string::npos) mkdirs(hp.substr(0, k)); invalidateDirCache(hp); }
	struct stat st;
	bool existed = stat(hp.c_str(), &st) == 0;
	if (existed && S_ISDIR(st.st_mode))
	{
		// directory handles (FILE_FLAG_BACKUP_SEMANTICS): a read-only descriptor of the directory
		int fd = open(hp.c_str(), O_RDONLY | O_DIRECTORY);
		auto* f = new File(); f->fd = fd; f->path = hp;
		ret(c, newHandle(f));
		return;
	}
	int fd = open(hp.c_str(), flags | O_CLOEXEC, 0644);
	if (fd < 0)
	{
		setLastError(errno == ENOENT ? (disp == 3 || disp == 5 ? 2 : 3) : errno == EEXIST ? 80 : 5);
		static std::atomic<int> failed{0};   // the game probes for many optional files: the first ones only
		if (failed.fetch_add(1) < 25) log("CreateFile %s (%s): failed", win.c_str(), hp.c_str());
		ret(c, ~0ull);
		return;
	}
	auto* f = new File(); f->fd = fd; f->path = hp;
	f->overlapped = (attrs & 0x40000000) != 0;
	uint64_t n;
	{ std::lock_guard<std::mutex> l(io.mu); n = io.opens++; io.lastOpen = win; io.openUs += nowUs() - t0; }
	static const char* traceOpen = getenv("W3_TRACE_OPEN");   // dev: log the imports after opening a matching file
	if (traceOpen && hp.find(traceOpen) != std::string::npos) thisThread().traceLeft = 80;
	bool lang = hp.find(".w3strings") != std::string::npos || hp.find(".w3speech") != std::string::npos;
	if (n < 40 || lang) log("open #%llu %s (from %llx)", (unsigned long long)n, win.c_str(), (unsigned long long)thisThread().lastCaller);   // start-up progress
	setLastError(existed && (disp == 2 || disp == 4) ? 183 : 0);
	ret(c, newHandle(f));
}
File* fileOf(uint64_t h)
{
	if (h == ~9ull || h == ~10ull || h == ~11ull) return (File*)getHandle(stdHandle((int)(~h) - 9), KFile);
	return (File*)getHandle(h, KFile);
}
}

IMPORT(KERNEL32, GetStdHandle) { int64_t n = (int64_t)arg(c, 0); ret(c, n >= -12 && n <= -10 ? stdHandle((int)(-10 - n)) : ~0ull); }
IMPORT(KERNEL32, SetStdHandle) { ret(c, 1); }
IMPORT(KERNEL32, GetFileType) { File* f = fileOf(arg(c, 0)); ret(c, !f ? 0 : f->console ? 2 : 1); }
IMPORT(KERNEL32, GetConsoleMode) { ret(c, 0); }
IMPORT(KERNEL32, GetConsoleCP) { ret(c, 437); }
IMPORT(KERNEL32, WriteConsoleW) { log("console: %s", narrowN(wstr(arg(c, 1)), (size_t)arg(c, 2)).c_str()); if (arg(c, 3)) guest::store<uint32_t>(arg(c, 3), (uint32_t)arg(c, 2)); ret(c, 1); }
IMPORT(KERNEL32, ReadConsoleW) { ret(c, 0); }
IMPORT(KERNEL32, PeekNamedPipe) { ret(c, 0); }

IMPORT(KERNEL32, CreateFileW) { openFile(c, narrow(wstr(arg(c, 0))), (uint32_t)arg(c, 1), (uint32_t)arg(c, 4), (uint32_t)arg(c, 5)); }
IMPORT(KERNEL32, CreateFileA) { openFile(c, ptr<const char>(arg(c, 0)), (uint32_t)arg(c, 1), (uint32_t)arg(c, 4), (uint32_t)arg(c, 5)); }

// ReadFile/WriteFile. With an OVERLAPPED the offset comes from it and the I/O completes at once:
// Internal = status, InternalHigh = bytes, hEvent signalled (the game's streaming waits on that event).
// whole transfers: a FUSE-backed storage (Android /storage/emulated) may return less than asked before the end of file


static ssize_t fullIoRaw(int fd, void* buf, size_t len, bool write, int64_t off);
static ssize_t fullIo(int fd, void* buf, size_t len, bool write, int64_t off)
{
	if (write) return fullIoRaw(fd, buf, len, write, off);
	timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	ssize_t r = fullIoRaw(fd, buf, len, write, off);
	clock_gettime(CLOCK_MONOTONIC, &b);
	uint64_t ns = (uint64_t)(b.tv_sec - a.tv_sec) * 1000000000ull + (uint64_t)(b.tv_nsec - a.tv_nsec);
	readCount.fetch_add(1, std::memory_order_relaxed);
	if (r > 0) readBytes.fetch_add((uint64_t)r, std::memory_order_relaxed);
	readNs.fetch_add(ns, std::memory_order_relaxed);
	if (focusTids[0].load(std::memory_order_relaxed) == (int)syscall(SYS_gettid)) readMainNs.fetch_add(ns, std::memory_order_relaxed);
	uint64_t m = readMaxNs.load(std::memory_order_relaxed);
	while (ns > m && !readMaxNs.compare_exchange_weak(m, ns, std::memory_order_relaxed)) {}
	return r;
}
static ssize_t fullIoRaw(int fd, void* buf, size_t len, bool write, int64_t off)
{
	size_t done = 0;
	while (done < len)
	{
		char* p = (char*)buf + done;
		ssize_t n = off >= 0 ? (write ? pwrite(fd, p, len - done, (off_t)(off + done)) : pread(fd, p, len - done, (off_t)(off + done)))
		                     : (write ? ::write(fd, p, len - done) : read(fd, p, len - done));
		if (n < 0) { if (errno == EINTR) continue; return done ? (ssize_t)done : -1; }
		if (n == 0) break;
		done += (size_t)n;
	}
	return (ssize_t)done;
}

static void fileIo(CPU* c, bool write)
{
	File* f = fileOf(arg(c, 0));
	if (!f) { setLastError(6); ret(c, 0); return; }
	void* buf = ptr<void>(arg(c, 1));
	size_t len = (uint32_t)arg(c, 2);
	uint64_t ov = arg(c, 4);
	ssize_t n;
	if (ov)
	{
		uint64_t off = guest::load<uint32_t>(ov + 16) | ((uint64_t)guest::load<uint32_t>(ov + 20) << 32);
		n = fullIo(f->fd, buf, len, write, (int64_t)off);
		if (!write && f->path.find("w3strings") != std::string::npos)
		{
			static std::atomic<int> k{0};
			if (k++ < 3) log("ReadFile (overlapped) %s: %zu asked at %llu, %zd read", f->path.c_str(), len, (unsigned long long)off, n);
		}
		if (n >= 0 && !f->overlapped) lseek(f->fd, (off_t)(off + n), SEEK_SET);
		bool eof = !write && n == 0 && len > 0;
		guest::store<uint64_t>(ov, n < 0 ? 0xC0000185ull : eof ? 0xC0000011ull : 0);   // STATUS_IO_DEVICE_ERROR / END_OF_FILE / SUCCESS
		guest::store<uint64_t>(ov + 8, n > 0 ? (uint64_t)n : 0);
		uint64_t ev = guest::load<uint64_t>(ov + 24) & ~1ull;
		if (ev) setEventHandle(ev);
		if (arg(c, 3)) guest::store<uint32_t>(arg(c, 3), n > 0 ? (uint32_t)n : 0);
		if (n < 0) { setLastError(23); ret(c, 0); return; }
		if (eof) { setLastError(38); ret(c, 0); return; }   // ERROR_HANDLE_EOF
		ret(c, 1);
		return;
	}
	n = fullIo(f->fd, buf, len, write, -1);
	if (!write && f->path.find("w3strings") != std::string::npos)
	{
		static std::atomic<int> k{0};
		if (k++ < 3) log("ReadFile %s: %zu asked, %zd read, at %lld", f->path.c_str(), len, n, (long long)lseek(f->fd, 0, SEEK_CUR));
	}
	if (arg(c, 3)) guest::store<uint32_t>(arg(c, 3), n > 0 ? (uint32_t)n : 0);
	if (n < 0) setLastError(write ? 29 : 30);
	ret(c, n >= 0);
}
IMPORT(KERNEL32, ReadFile) { fileIo(c, false); }
IMPORT(KERNEL32, WriteFile) { fileIo(c, true); }
IMPORT(KERNEL32, SetFilePointerEx)
{
	File* f = fileOf(arg(c, 0));
	if (!f) { setLastError(6); ret(c, 0); return; }
	off_t r = lseek(f->fd, (off_t)(int64_t)arg(c, 1), (int)arg(c, 3));
	if (r < 0) { setLastError(131); ret(c, 0); return; }
	if (arg(c, 2)) guest::store<int64_t>(arg(c, 2), r);
	ret(c, 1);
}
IMPORT(KERNEL32, SetFilePointer)
{
	File* f = fileOf(arg(c, 0));
	if (!f) { setLastError(6); ret(c, 0xffffffffu); return; }
	int64_t dist = (int32_t)arg(c, 1);
	if (arg(c, 2)) dist = (int64_t)(((uint64_t)guest::load<uint32_t>(arg(c, 2)) << 32) | (uint32_t)arg(c, 1));
	off_t r = lseek(f->fd, (off_t)dist, (int)arg(c, 3));
	if (r < 0) { setLastError(131); ret(c, 0xffffffffu); return; }
	if (arg(c, 2)) guest::store<uint32_t>(arg(c, 2), (uint32_t)((uint64_t)r >> 32));
	ret(c, (uint32_t)r);
}
IMPORT(KERNEL32, GetFileSizeEx)
{
	File* f = fileOf(arg(c, 0));
	struct stat st;
	if (!f || fstat(f->fd, &st)) { ret(c, 0); return; }
	guest::store<int64_t>(arg(c, 1), st.st_size);
	ret(c, 1);
}
IMPORT(KERNEL32, GetFileSize)
{
	File* f = fileOf(arg(c, 0));
	struct stat st;
	if (!f || fstat(f->fd, &st)) { ret(c, 0xffffffffu); return; }
	if (arg(c, 1)) guest::store<uint32_t>(arg(c, 1), (uint32_t)((uint64_t)st.st_size >> 32));
	ret(c, (uint32_t)st.st_size);
}
IMPORT(KERNEL32, GetFileTime)
{
	File* f = fileOf(arg(c, 0));
	struct stat st;
	if (!f || fstat(f->fd, &st)) { ret(c, 0); return; }
	uint64_t t = toFileTime(st.st_mtime);
	for (int i = 1; i <= 3; i++) if (arg(c, i)) guest::store<uint64_t>(arg(c, i), t);
	ret(c, 1);
}
IMPORT(KERNEL32, GetFileInformationByHandle)
{
	File* f = fileOf(arg(c, 0));
	struct stat st;
	if (!f || fstat(f->fd, &st)) { ret(c, 0); return; }
	uint8_t* o = ptr<uint8_t>(arg(c, 1));
	memset(o, 0, 52);
	*(uint32_t*)o = attrsOf(st);
	uint64_t t = toFileTime(st.st_mtime);
	memcpy(o + 4, &t, 8); memcpy(o + 12, &t, 8); memcpy(o + 20, &t, 8);
	*(uint32_t*)(o + 28) = (uint32_t)st.st_dev;
	*(uint32_t*)(o + 32) = (uint32_t)((uint64_t)st.st_size >> 32);
	*(uint32_t*)(o + 36) = (uint32_t)st.st_size;
	*(uint32_t*)(o + 40) = 1;
	*(uint32_t*)(o + 44) = (uint32_t)((uint64_t)st.st_ino >> 32);
	*(uint32_t*)(o + 48) = (uint32_t)st.st_ino;
	ret(c, 1);
}
IMPORT(KERNEL32, GetFileInformationByHandleEx) { setLastError(50); ret(c, 0); }
IMPORT(KERNEL32, FlushFileBuffers) { ret(c, 1); }
IMPORT(KERNEL32, SetEndOfFile)
{
	File* f = fileOf(arg(c, 0));
	if (!f) { ret(c, 0); return; }
	off_t pos = lseek(f->fd, 0, SEEK_CUR);
	ret(c, ftruncate(f->fd, pos) == 0);
}
IMPORT(KERNEL32, LockFileEx) { ret(c, 1); }
IMPORT(KERNEL32, UnlockFileEx) { ret(c, 1); }
IMPORT(KERNEL32, LockFile) { ret(c, 1); }
IMPORT(KERNEL32, UnlockFile) { ret(c, 1); }

static uint32_t fileAttrs(const std::string& win)
{
	struct stat st;
	if (stat(hostPath(win).c_str(), &st)) { setLastError(2); return 0xffffffffu; }
	return attrsOf(st);
}
IMPORT(KERNEL32, GetFileAttributesW) { ret(c, fileAttrs(narrow(wstr(arg(c, 0))))); }
IMPORT(KERNEL32, GetFileAttributesA) { ret(c, fileAttrs(ptr<const char>(arg(c, 0)))); }
IMPORT(KERNEL32, GetFileAttributesExW)
{
	struct stat st;
	if (stat(hostPath(narrow(wstr(arg(c, 0)))).c_str(), &st)) { setLastError(2); ret(c, 0); return; }
	uint8_t* o = ptr<uint8_t>(arg(c, 2));
	*(uint32_t*)o = attrsOf(st);
	uint64_t t = toFileTime(st.st_mtime);
	memcpy(o + 4, &t, 8); memcpy(o + 12, &t, 8); memcpy(o + 20, &t, 8);
	*(uint32_t*)(o + 28) = (uint32_t)((uint64_t)st.st_size >> 32);
	*(uint32_t*)(o + 32) = (uint32_t)st.st_size;
	ret(c, 1);
}
IMPORT(KERNEL32, SetFileAttributesW) { ret(c, 1); }
IMPORT(KERNEL32, CreateDirectoryW)
{
	std::string hp = hostPath(narrow(wstr(arg(c, 0))));
	if (mkdir(hp.c_str(), 0755)) { setLastError(errno == EEXIST ? 183 : 3); ret(c, 0); return; }
	invalidateDirCache(hp);
	ret(c, 1);
}
IMPORT(KERNEL32, RemoveDirectoryW) { std::string hp = hostPath(narrow(wstr(arg(c, 0)))); invalidateDirCache(hp); ret(c, rmdir(hp.c_str()) == 0); }
// slow file operations (shared storage is slow) and the first ones of each kind, into the log: what the game
// copies and deletes while it runs
static uint64_t msNow() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static void noteFileOp(const char* what, const std::string& a, const std::string& b, uint64_t t0)
{
	static std::atomic<int> count{0};
	uint64_t ms = msNow() - t0;
	int n = count.fetch_add(1);
	if (n < 40 || ms >= 10) log("%s %s%s%s: %llu ms (call %d)", what, a.c_str(), b.empty() ? "" : " -> ", b.c_str(), (unsigned long long)ms, n + 1);
}
static bool isSettingsBackup(const std::string& p) { return p.size() >= 17 && p.compare(p.size() - 17, 17, "user.settings.bak") == 0; }
IMPORT(KERNEL32, DeleteFileW)
{
	uint64_t t0 = msNow();
	std::string hp = hostPath(narrow(wstr(arg(c, 0))));
	// the game re-saves user.settings every 10-20 s even unchanged, backing it up each time: on Android's shared
	// storage the four file operations cost 30-60 ms on the main thread (a hitch). The backup is dropped.
	if (isSettingsBackup(hp)) { ret(c, 1); return; }
	invalidateDirCache(hp);
	bool ok = unlink(hp.c_str()) == 0;
	noteFileOp("DeleteFile", hp, "", t0);
	ret(c, ok);
}
IMPORT(KERNEL32, DeleteFileA) { std::string hp = hostPath(ptr<const char>(arg(c, 0))); invalidateDirCache(hp); ret(c, unlink(hp.c_str()) == 0); }
IMPORT(KERNEL32, MoveFileExW)
{
	std::string a = hostPath(narrow(wstr(arg(c, 0)))), b = hostPath(narrow(wstr(arg(c, 1))));
	invalidateDirCache(a); invalidateDirCache(b);
	ret(c, rename(a.c_str(), b.c_str()) == 0);
}
IMPORT(KERNEL32, CopyFileW)
{
	uint64_t t0 = msNow();
	struct Note { const char* w; std::string a, b; uint64_t t; ~Note() { noteFileOp(w, a, b, t); } };
	std::string a = hostPath(narrow(wstr(arg(c, 0)))), b = hostPath(narrow(wstr(arg(c, 1))));
	if (isSettingsBackup(b)) { ret(c, 1); return; }
	Note note{"CopyFile", a, b, t0};
	// the game rewrites user.settings while it runs (each time: delete, copy to .bak, delete, write): which lines
	// changed since the last time, to find what makes it save
	if (a.size() >= 13 && a.compare(a.size() - 13, 13, "user.settings") == 0)
	{
		static std::vector<std::string> last;
		std::vector<std::string> now;
		if (FILE* f = fopen(a.c_str(), "rb")) { char line[512]; while (fgets(line, sizeof line, f)) { std::string l(line); while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back(); now.push_back(l); } fclose(f); }
		if (!last.empty())
		{
			std::string sec, changes;
			int n = 0;
			std::map<std::string, std::string> before;
			for (auto& l : last) { if (!l.empty() && l[0] == '[') sec = l; else before[sec + l.substr(0, l.find('='))] = l; }
			sec.clear();
			for (auto& l : now)
			{
				if (!l.empty() && l[0] == '[') { sec = l; continue; }
				auto it = before.find(sec + l.substr(0, l.find('=')));
				if ((it == before.end() || it->second != l) && n++ < 6) changes += " " + sec + l + ";";
			}
			log("user.settings saved by the game: %d lines changed:%s", n, changes.c_str());
		}
		last = now;
	}
	FILE* in = fopen(a.c_str(), "rb");
	if (!in) { setLastError(2); ret(c, 0); return; }
	if (arg(c, 2)) { struct stat st; if (stat(b.c_str(), &st) == 0) { fclose(in); setLastError(80); ret(c, 0); return; } }
	FILE* out = fopen(b.c_str(), "wb");
	if (!out) { fclose(in); ret(c, 0); return; }
	char buf[65536];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
	fclose(in); fclose(out);
	ret(c, 1);
}

// ---- directory search (WIN32_FIND_DATAW: 592 bytes)
static void fillFind(uint64_t out, const std::string& dir, const std::string& name)
{
	uint8_t* o = ptr<uint8_t>(out);
	memset(o, 0, 592);
	struct stat st{};
	stat((dir + "/" + name).c_str(), &st);
	*(uint32_t*)o = attrsOf(st);
	uint64_t t = toFileTime(st.st_mtime);
	memcpy(o + 4, &t, 8); memcpy(o + 12, &t, 8); memcpy(o + 20, &t, 8);
	*(uint32_t*)(o + 28) = (uint32_t)((uint64_t)st.st_size >> 32);
	*(uint32_t*)(o + 32) = (uint32_t)st.st_size;
	putW(out + 44, 260, widen(name));
}
// Windows wildcards: "*.*" is everything, and a trailing '.' means "no extension" ("content\\*." lists the
// content0, content1... folders; fnmatch would only give "." and "..").
static bool winMatch(const std::string& pat, const std::string& name)
{
	if (pat == "*" || pat == "*.*") return true;
	if (pat.size() > 1 && pat.back() == '.')
	{
		if (name == "." || name == "..") return true;
		if (name.find('.') != std::string::npos) return false;
		return fnmatch(pat.substr(0, pat.size() - 1).c_str(), name.c_str(), 0) == 0;
	}
	return fnmatch(pat.c_str(), name.c_str(), 0) == 0;
}
IMPORT(KERNEL32, FindFirstFileExW)
{
	uint64_t t0 = nowUs();
	std::string win = narrow(wstr(arg(c, 0)));
	size_t k = win.find_last_of("\\/");
	std::string pattern = k == std::string::npos ? win : win.substr(k + 1);
	std::string dirWin = k == std::string::npos ? "." : win.substr(0, k);
	auto* f = new Find();
	f->dir = hostPath(dirWin);
	f->pattern = lower(pattern);
	for (const std::string& n : listDir(f->dir)->names)
		if (winMatch(f->pattern, lower(n))) f->names.push_back(n);
	uint64_t n;
	{ std::lock_guard<std::mutex> l(io.mu); n = io.finds++; io.lastFind = win; io.findUs += nowUs() - t0; }
	if (n < 15) log("find #%llu %s -> %zu", (unsigned long long)n, win.c_str(), f->names.size());
	if (f->names.empty()) { delete f; setLastError(2); ret(c, ~0ull); return; }
	fillFind(arg(c, 2), f->dir, f->names[0]);
	f->next = 1;
	ret(c, newHandle(f));
}
IMPORT(KERNEL32, FindNextFileW)
{
	auto* f = (Find*)getHandle(arg(c, 0), KFind);
	if (!f || f->next >= f->names.size()) { setLastError(18); ret(c, 0); return; }
	fillFind(arg(c, 1), f->dir, f->names[f->next++]);
	ret(c, 1);
}
IMPORT(KERNEL32, FindClose) { closeHandle(arg(c, 0)); ret(c, 1); }

// ---- paths and directories
static std::u16string& curDir() { return currentDir(); }
IMPORT(KERNEL32, GetCurrentDirectoryW)
{
	uint32_t cap = (uint32_t)arg(c, 0);
	ret(c, putW(arg(c, 1), cap, curDir()));
}
static std::u16string fullPath(std::u16string p);
IMPORT(KERNEL32, SetCurrentDirectoryW) { curDir() = fullPath(wstr(arg(c, 0))); log("SetCurrentDirectory(%s)", narrow(curDir().c_str()).c_str()); ret(c, 1); }
static std::u16string fullPath(std::u16string p)
{
	bool abs = p.size() >= 2 && p[1] == u':';
	if (!abs) p = curDir() + u"\\" + p;
	// collapse . and ..
	std::vector<std::u16string> parts;
	std::u16string cur;
	for (size_t i = 0; i <= p.size(); i++)
	{
		if (i == p.size() || p[i] == u'\\' || p[i] == u'/')
		{
			if (cur == u"..") { if (parts.size() > 1) parts.pop_back(); }
			else if (!cur.empty() && cur != u".") parts.push_back(cur);
			cur.clear();
		}
		else cur += p[i];
	}
	std::u16string o;
	for (size_t i = 0; i < parts.size(); i++) o += (i ? u"\\" : u"") + parts[i];
	if (parts.size() == 1) o += u"\\";
	return o;
}
IMPORT(KERNEL32, GetFullPathNameW)
{
	std::u16string r = fullPath(wstr(arg(c, 0)));
	uint32_t n = putW(arg(c, 2), (uint32_t)arg(c, 1), r);
	if (arg(c, 3) && n == r.size())
	{
		size_t k = r.find_last_of(u'\\');
		guest::store<uint64_t>(arg(c, 3), k == std::u16string::npos ? 0 : arg(c, 2) + 2 * (k + 1));
	}
	ret(c, n);
}
IMPORT(KERNEL32, GetFullPathNameA)
{
	std::string r = narrow(fullPath(widen(ptr<const char>(arg(c, 0)))).c_str());
	ret(c, putA(arg(c, 2), (uint32_t)arg(c, 1), r));
}
IMPORT(KERNEL32, GetTempPathW) { mkdirs(config.dataRoot + "/drive_c/Temp"); ret(c, putW(arg(c, 1), (uint32_t)arg(c, 0), u"C:\\Temp\\")); }
IMPORT(KERNEL32, GetTempPathA) { mkdirs(config.dataRoot + "/drive_c/Temp"); ret(c, putA(arg(c, 1), (uint32_t)arg(c, 0), "C:\\Temp\\")); }
IMPORT(KERNEL32, GetDriveTypeW) { ret(c, 3); }
IMPORT(KERNEL32, GetDiskFreeSpaceExW)
{
	struct statvfs v;
	statvfs(config.gameRoot.c_str(), &v);
	uint64_t fr = (uint64_t)v.f_bavail * v.f_frsize, total = (uint64_t)v.f_blocks * v.f_frsize;
	if (arg(c, 1)) guest::store<uint64_t>(arg(c, 1), fr);
	if (arg(c, 2)) guest::store<uint64_t>(arg(c, 2), total);
	if (arg(c, 3)) guest::store<uint64_t>(arg(c, 3), fr);
	ret(c, 1);
}
static void diskFree(CPU* c)
{
	struct statvfs v;
	statvfs(config.gameRoot.c_str(), &v);
	if (arg(c, 1)) guest::store<uint32_t>(arg(c, 1), 8);
	if (arg(c, 2)) guest::store<uint32_t>(arg(c, 2), 512);
	if (arg(c, 3)) guest::store<uint32_t>(arg(c, 3), (uint32_t)std::min<uint64_t>(0xffffffffu, (uint64_t)v.f_bavail * v.f_frsize / 4096));
	if (arg(c, 4)) guest::store<uint32_t>(arg(c, 4), (uint32_t)std::min<uint64_t>(0xffffffffu, (uint64_t)v.f_blocks * v.f_frsize / 4096));
	ret(c, 1);
}
IMPORT(KERNEL32, GetDiskFreeSpaceW) { diskFree(c); }
IMPORT(KERNEL32, GetDiskFreeSpaceA) { diskFree(c); }
IMPORT(KERNEL32, GetVolumeInformationW)
{
	if (arg(c, 1)) putW(arg(c, 1), (uint32_t)arg(c, 2), u"WITCHER");
	if (arg(c, 3)) guest::store<uint32_t>(arg(c, 3), 0x1234abcd);
	if (arg(c, 4)) guest::store<uint32_t>(arg(c, 4), 255);
	if (arg(c, 5)) guest::store<uint32_t>(arg(c, 5), 0x3);
	if (arg(c, 6)) putW(arg(c, 6), (uint32_t)arg(c, 7), u"NTFS");
	ret(c, 1);
}

// ---- file mappings: read-only views of whole files (mmap)
// INVALID_HANDLE_VALUE: memory backed by the paging file, shared between views (and by name)
static uint64_t anonMapping(uint64_t size, const std::string& name)
{
	static std::mutex mu;
	static std::map<std::string, Mapping*> named;
	std::lock_guard<std::mutex> l(mu);
	if (!name.empty())
		if (auto it = named.find(name); it != named.end()) { setLastError(183); return newHandle(it->second); }   // ERROR_ALREADY_EXISTS
	int fd = (int)syscall(__NR_memfd_create, "w3map", 0);   // Android has no /tmp
	if (fd < 0)
	{
		std::string path = std::string(getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp") + "/w3mapXXXXXX";
		fd = mkstemp(&path[0]);
		if (fd < 0) { setLastError(8); return 0; }
		unlink(path.c_str());
	}
	if (ftruncate(fd, (off_t)size)) { close(fd); setLastError(8); return 0; }
	auto* m = new Mapping();
	m->fd = fd; m->size = size; m->shared = true;
	if (!name.empty()) named[name] = m;
	setLastError(0);
	return newHandle(m);
}
IMPORT(KERNEL32, CreateFileMappingW)
{
	if (arg(c, 0) == ~0ull)
	{
		uint64_t size = ((uint64_t)(uint32_t)arg(c, 3) << 32) | (uint32_t)arg(c, 4);
		ret(c, anonMapping(size, arg(c, 5) ? narrow(wstr(arg(c, 5))) : ""));
		return;
	}
	File* f = fileOf(arg(c, 0));
	if (!f) { setLastError(6); ret(c, 0); return; }
	auto* m = new Mapping();
	m->fd = dup(f->fd);
	struct stat st;
	fstat(m->fd, &st);
	m->size = ((uint64_t)(uint32_t)arg(c, 3) << 32) | (uint32_t)arg(c, 4);
	if (!m->size) m->size = st.st_size;
	ret(c, newHandle(m));
}
IMPORT(KERNEL32, CreateFileMappingA)
{
	if (arg(c, 0) == ~0ull)
	{
		uint64_t size = ((uint64_t)(uint32_t)arg(c, 3) << 32) | (uint32_t)arg(c, 4);
		ret(c, anonMapping(size, arg(c, 5) ? std::string(ptr<const char>(arg(c, 5))) : ""));
		return;
	}
	imp_KERNEL32_CreateFileMappingW(c);
}
IMPORT(KERNEL32, MapViewOfFile)
{
	auto* m = (Mapping*)getHandle(arg(c, 0), KMapping);
	if (!m) { setLastError(6); ret(c, 0); return; }
	uint64_t off = ((uint64_t)(uint32_t)arg(c, 2) << 32) | (uint32_t)arg(c, 3), size = arg(c, 4);
	if (!size) size = m->size - off;
	void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, m->shared ? MAP_SHARED : MAP_PRIVATE, m->fd, (off_t)off);
	ret(c, p == MAP_FAILED ? 0 : (uint64_t)(uintptr_t)p);
}
IMPORT(KERNEL32, UnmapViewOfFile) { ret(c, 1); }
IMPORT(KERNEL32, FlushViewOfFile) { ret(c, 1); }
