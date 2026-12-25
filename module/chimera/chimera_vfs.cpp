/* chimera_vfs.cpp - the core's virtual disk and the machine's clock and
 * entropy, as the C library calls the guest makes.
 *
 * /game is the game/ folder of the project's zip, read through the host
 * descriptor Chimera mounted (never extracted into memory); writes there,
 * and on /renpy, are kept in memory nodes over the read-only source, so the
 * archive is untouched and what a game writes is in the machine's state.
 * /py is the runtime archive built into the core; /user, /tmp and an overlay
 * on /renpy are memory nodes; /dev/null discards and /dev/urandom is the
 * splitmix stream in the state.
 *
 * The libc entry points are reached through the linker's --wrap in both
 * flavours, so the native reference and the sandbox run the same virtual
 * disk and the same clock.
 */
#define _GNU_SOURCE 1
#include "chimera_core.h"

#include <zlib.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/utsname.h>
#include <sys/select.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <limits.h>
#include <algorithm>
#include <string>
#include <vector>

extern "C" const uint8_t chimera_runtime_pak_start[];
extern "C" const uint8_t chimera_runtime_pak_end[];

extern "C" int __real_open(const char *, int, ...);
extern "C" int __real_close(int);
extern "C" ssize_t __real_read(int, void *, size_t);
extern "C" ssize_t __real_write(int, const void *, size_t);
extern "C" ssize_t __real_pread(int, void *, size_t, off_t);
extern "C" ssize_t __real_pwrite(int, const void *, size_t, off_t);
extern "C" off_t __real_lseek(int, off_t, int);
extern "C" int __real_unlink(const char *);
extern "C" int __real_rmdir(const char *);
extern "C" int __real_dup(int);
extern "C" int __real_dup2(int, int);
extern "C" int __real_fcntl(int, int, ...);

/* ---- the machine's clock and entropy ----------------------------------- */

double chimera_now_seconds(void)
{
	return (double)g_state.start_time + (double)g_state.frame_count / (double)(g_state.fps ? g_state.fps : 60);
}

void chimera_now_timespec(int64_t *sec, int32_t *nsec)
{
	uint64_t fps = g_state.fps ? g_state.fps : 60;
	__uint128_t ns = (__uint128_t)(uint64_t)g_state.start_time * 1000000000ull +
		(__uint128_t)g_state.frame_count * 1000000000ull / fps;
	*sec = (int64_t)(ns / 1000000000ull);
	*nsec = (int32_t)(ns % 1000000000ull);
}

static void chimera_mono_timespec(int64_t *sec, int32_t *nsec)
{
	uint64_t fps = g_state.fps ? g_state.fps : 60;
	__uint128_t ns = (__uint128_t)g_state.frame_count * 1000000000ull / fps;
	*sec = (int64_t)(ns / 1000000000ull);
	*nsec = (int32_t)(ns % 1000000000ull);
}

void chimera_random_bytes(uint8_t *out, size_t n)
{
	uint64_t s = g_state.entropy_state;
	if (s == 0)
		s = 0x4368696d65726121ull;
	size_t i = 0;
	while (i < n) {
		s += 0x9E3779B97F4A7C15ull;
		uint64_t z = s;
		z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
		z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
		z ^= z >> 31;
		for (int j = 0; j < 8 && i < n; j++, i++)
			out[i] = (uint8_t)(z >> (8 * j));
	}
	g_state.entropy_state = s;
}

/* ---- little-endian helpers --------------------------------------------- */
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

/* ---- the runtime archive (in read-only memory) ------------------------- */
struct PakEntry {
	uint32_t offset, csize, usize;
	const char *name;
	uint16_t nlen;
};

static uint32_t pak_count = 0;
static const uint8_t *pak_entries = nullptr;

static void pak_parse(void)
{
	if (pak_entries)
		return;
	const uint8_t *p = chimera_runtime_pak_start;
	const uint8_t *end = chimera_runtime_pak_end;
	if ((size_t)(end - p) < 8 || memcmp(p, "CHPAK1\0\0", 8) != 0)
		return;
	pak_count = rd32(p + 8);
	pak_entries = p + 12;
}

static const PakEntry *pak_find(const char *key)
{
	pak_parse();
	size_t klen = strlen(key);
	const uint8_t *p = pak_entries;
	for (uint32_t i = 0; i < pak_count; i++) {
		uint16_t nlen = rd16(p);
		const char *name = (const char *)(p + 2);
		if (nlen == klen && memcmp(name, key, klen) == 0) {
			static PakEntry e;
			e.name = name;
			e.nlen = nlen;
			p += 2 + nlen;
			e.offset = rd32(p);
			e.csize = rd32(p + 4);
			e.usize = rd32(p + 8);
			return &e;
		}
		p += 2 + nlen + 12;
	}
	return nullptr;
}

/* the archive key for a virtual path, or nullptr when no archive holds it */
static const char *archive_key(const char *path)
{
	if (strcmp(path, "/renpy.py") == 0)
		return path + 1;
	if (strncmp(path, "/renpy/", 7) == 0)
		return path + 1;
	if (strncmp(path, "/py/", 4) == 0)
		return path + 1;
	return nullptr;
}

static bool archive_is_dir(const char *path)
{
	if (strcmp(path, "/renpy") == 0 || strcmp(path, "/py") == 0)
		return true;
	const char *key = archive_key(path);
	if (!key || *key == 0)
		return false;
	std::string pre(key);
	pre += '/';
	pak_parse();
	const uint8_t *p = pak_entries;
	for (uint32_t i = 0; i < pak_count; i++) {
		uint16_t nlen = rd16(p);
		const char *name = (const char *)(p + 2);
		if (nlen >= pre.size() && memcmp(name, pre.data(), pre.size()) == 0)
			return true;
		p += 2 + nlen + 12;
	}
	(void)archive_key;
	/* /renpy.py is a file */
	return false;
}

static bool archive_is_root_dir(const char *path)
{
	return strcmp(path, "/renpy") == 0 || strcmp(path, "/py") == 0 || strcmp(path, "/renpy/common") == 0;
}

static void archive_add_children(const char *dirpath, std::vector<std::string> &names)
{
	pak_parse();
	if (strcmp(dirpath, "/") == 0) {
		const uint8_t *p = pak_entries;
		for (uint32_t i = 0; i < pak_count; i++) {
			uint16_t nlen = rd16(p);
			const char *name = (const char *)(p + 2);
			uint16_t j = 0;
			while (j < nlen && name[j] != '/')
				j++;
			names.emplace_back(name, j);
			p += 2 + nlen + 12;
		}
		return;
	}
	if (strcmp(dirpath, "/renpy") == 0 || strcmp(dirpath, "/py") == 0 ||
			strncmp(dirpath, "/renpy/", 7) == 0 || strncmp(dirpath, "/py/", 4) == 0) {
		const char *key = dirpath + 1;
		std::string pre(key);
		pre += '/';
		const uint8_t *p = pak_entries;
		for (uint32_t i = 0; i < pak_count; i++) {
			uint16_t nlen = rd16(p);
			const char *name = (const char *)(p + 2);
			if (nlen > pre.size() && memcmp(name, pre.data(), pre.size()) == 0) {
				const char *rest = name + pre.size();
				uint16_t restlen = nlen - (uint16_t)pre.size();
				uint16_t j = 0;
				while (j < restlen && rest[j] != '/')
					j++;
				names.emplace_back(rest, j);
			}
			p += 2 + nlen + 12;
		}
	}
}

/* ---- the game zip ------------------------------------------------------ */
struct ZipEntry {
	char *name;
	uint64_t lho;
	uint64_t csize;
	uint64_t usize;
	uint32_t method;
	uint64_t data_off;
};

static ZipEntry *zip_entries = nullptr;
static uint32_t zip_count = 0;
static char vfs_error_buf[512];
static int vfs_has_game = 0;

static ssize_t host_pread(int fd, void *buf, size_t n, int64_t off)
{
	uint8_t *b = (uint8_t *)buf;
	size_t got = 0;
	while (got < n) {
		ssize_t r = __real_pread(fd, b + got, n - got, (off_t)(off + (int64_t)got));
		if (r <= 0)
			break;
		got += (size_t)r;
	}
	return (ssize_t)got;
}

static int parse_zip(int fd, ZipEntry **out_entries, uint32_t *out_count)
{
	off_t end = __real_lseek(fd, 0, SEEK_END);
	if (end < 22)
		return 0;
	uint64_t scan = end > 65557 ? 65557 : (uint64_t)end;
	uint8_t *tail = (uint8_t *)malloc((size_t)scan);
	if (!tail)
		return 0;
	if (host_pread(fd, tail, (size_t)scan, (int64_t)(end - (off_t)scan)) != (ssize_t)scan) {
		free(tail);
		return 0;
	}
	int64_t eocd = -1;
	for (int64_t i = (int64_t)scan - 22; i >= 0; i--) {
		if (rd32(tail + i) == 0x06054b50u) {
			eocd = i;
			break;
		}
	}
	if (eocd < 0) {
		free(tail);
		return 0;
	}
	uint32_t count = rd16(tail + eocd + 10);
	uint32_t cdsize = rd32(tail + eocd + 12);
	uint32_t cdoff = rd32(tail + eocd + 16);
	free(tail);
	if (count == 0xFFFFu || cdsize == 0xFFFFFFFFu || cdoff == 0xFFFFFFFFu)
		return 0; /* zip64 is not used by Ren'Py's game archives */

	uint8_t *cd = (uint8_t *)malloc(cdsize ? cdsize : 1);
	if (!cd)
		return 0;
	if (host_pread(fd, cd, cdsize, (int64_t)cdoff) != (ssize_t)cdsize) {
		free(cd);
		return 0;
	}
	/* Find the game directory the archive carries. A zip of just the game
	 * folder has game/ at the top (or its entries at the top, as the
	 * hand-written movie test writes it). A released Ren'Py game zip wraps
	 * that folder in one top-level directory named for the game, with the
	 * engine and launchers beside it; /game is <top>/game/ in that case,
	 * and everything else in the archive is left out of the virtual disk. */
	std::string game_prefix;
	uint32_t pos = 0;
	for (uint32_t i = 0; i < count && pos + 46 <= cdsize; i++) {
		if (rd32(cd + pos) != 0x02014b50u)
			break;
		uint32_t nlen = rd16(cd + pos + 28);
		uint32_t elen = rd16(cd + pos + 30);
		uint32_t clen = rd16(cd + pos + 32);
		if (pos + 46 + nlen + elen + clen > cdsize)
			break;
		const uint8_t *name = cd + pos + 46;
		pos += 46 + nlen + elen + clen;
		if (nlen >= 5 && memcmp(name, "game/", 5) == 0) {
			game_prefix.assign("game/", 5);
			break;
		}
		if (game_prefix.empty()) {
			const uint8_t *slash = (const uint8_t *)memchr(name, '/', nlen);
			if (slash && slash > name) {
				size_t at = (size_t)(slash - name) + 1;
				if (nlen >= at + 5 && memcmp(name + at, "game/", 5) == 0)
					game_prefix.assign((const char *)name, at + 5);
			}
		}
	}
	ZipEntry *ents = (ZipEntry *)calloc(count ? count : 1, sizeof(ZipEntry));
	if (!ents) {
		free(cd);
		return 0;
	}
	uint32_t n = 0;
	pos = 0;
	for (uint32_t i = 0; i < count && pos + 46 <= cdsize; i++) {
		if (rd32(cd + pos) != 0x02014b50u)
			break;
		uint32_t method = rd16(cd + pos + 10);
		uint32_t flags = rd16(cd + pos + 8);
		uint32_t csize = rd32(cd + pos + 20);
		uint32_t usize = rd32(cd + pos + 24);
		uint32_t nlen = rd16(cd + pos + 28);
		uint32_t elen = rd16(cd + pos + 30);
		uint32_t clen = rd16(cd + pos + 32);
		uint32_t lho = rd32(cd + pos + 42);
		if (pos + 46 + nlen + elen + clen > cdsize)
			break;
		const char *name = (const char *)(cd + pos + 46);
		(void)flags;
		pos += 46 + nlen + elen + clen;
		if (nlen == 0 || name[nlen - 1] == '/')
			continue;
		size_t start = 0;
		if (!game_prefix.empty()) {
			if (nlen <= game_prefix.size() || memcmp(name, game_prefix.data(), game_prefix.size()) != 0)
				continue;
			start = game_prefix.size();
		}
		size_t keep = nlen - start;
		if (keep == 0)
			continue;
		ents[n].method = method;
		ents[n].lho = lho;
		ents[n].csize = csize;
		ents[n].usize = usize;
		ents[n].data_off = 0;
		ents[n].name = (char *)malloc(keep + 1);
		if (!ents[n].name) {
			free(cd);
			return 0;
		}
		memcpy(ents[n].name, name + start, keep);
		ents[n].name[keep] = 0;
		n++;
	}
	free(cd);
	for (uint32_t i = 0; i < n; i++) {
		uint8_t lh[30];
		if (host_pread(fd, lh, 30, (int64_t)ents[i].lho) == 30 && rd32(lh) == 0x04034b50u) {
			uint32_t lnlen = rd16(lh + 26);
			uint32_t lelen = rd16(lh + 28);
			ents[i].data_off = ents[i].lho + 30 + lnlen + lelen;
		} else {
			ents[i].data_off = 0;
		}
	}
	*out_entries = ents;
	*out_count = n;
	return 1;
}

static void free_zip_entries(ZipEntry *ents, uint32_t count)
{
	if (!ents)
		return;
	for (uint32_t i = 0; i < count; i++)
		free(ents[i].name);
	free(ents);
}

static ZipEntry *zip_find(const char *key)
{
	for (uint32_t i = 0; i < zip_count; i++)
		if (strcmp(zip_entries[i].name, key) == 0)
			return &zip_entries[i];
	return nullptr;
}

static bool zip_is_dir(const char *path)
{
	if (strcmp(path, "/game") == 0)
		return true;
	if (strncmp(path, "/game/", 6) != 0)
		return false;
	const char *rest = path + 6;
	if (!*rest)
		return true;
	size_t rlen = strlen(rest);
	for (uint32_t i = 0; i < zip_count; i++) {
		const char *n = zip_entries[i].name;
		if (strncmp(n, rest, rlen) == 0 && n[rlen] == '/')
			return true;
	}
	return false;
}

static void zip_add_children(const char *dirpath, std::vector<std::string> &names)
{
	if (strncmp(dirpath, "/game", 5) != 0)
		return;
	const char *rest = "";
	if (strcmp(dirpath, "/game") == 0)
		rest = "";
	else if (strncmp(dirpath, "/game/", 6) == 0)
		rest = dirpath + 6;
	else
		return;
	size_t rlen = strlen(rest);
	for (uint32_t i = 0; i < zip_count; i++) {
		const char *n = zip_entries[i].name;
		if (rlen) {
			if (strncmp(n, rest, rlen) != 0 || n[rlen] != '/')
				continue;
			n += rlen + 1;
		}
		const char *slash = strchr(n, '/');
		if (slash)
			names.emplace_back(n, slash - n);
		else
			names.emplace_back(n);
	}
}

/* Read only the first `want` uncompressed bytes of a zip entry. Compressed
 * archives (a game's .rpa can be hundreds of megabytes) are streamed just
 * far enough to produce the header instead of inflating the whole entry. */
static int zip_read_prefix_entry(int fd, const ZipEntry *e, uint8_t *out, size_t want, size_t *got)
{
	*got = 0;
	if (want == 0 || e->usize == 0)
		return 0;
	size_t need = e->usize < (uint64_t)want ? (size_t)e->usize : want;
	if (e->method == 0) {
		if (host_pread(fd, out, need, (int64_t)e->data_off) != (ssize_t)need)
			return 0;
		*got = need;
		return 1;
	}
	if (e->method != 8)
		return 0;
	z_stream strm;
	memset(&strm, 0, sizeof strm);
	if (inflateInit2(&strm, -MAX_WBITS) != Z_OK)
		return 0;
	uint8_t inbuf[4096];
	uint64_t off = 0;
	size_t produced = 0;
	int rc = Z_OK;
	while (produced < need && off < e->csize) {
		size_t chunk = (size_t)(e->csize - off);
		if (chunk > sizeof inbuf)
			chunk = sizeof inbuf;
		if (host_pread(fd, inbuf, chunk, (int64_t)(e->data_off + off)) != (ssize_t)chunk) {
			rc = Z_DATA_ERROR;
			break;
		}
		off += chunk;
		strm.next_in = inbuf;
		strm.avail_in = (uInt)chunk;
		while (strm.avail_in > 0 && produced < need) {
			strm.next_out = out + produced;
			strm.avail_out = (uInt)(need - produced);
			rc = inflate(&strm, Z_SYNC_FLUSH);
			produced = (size_t)(strm.next_out - out);
			if (rc == Z_STREAM_END)
				break;
			if (rc == Z_BUF_ERROR) {
				if (strm.avail_in == 0) {
					rc = Z_OK;
					break;
				}
				break;
			}
			if (rc != Z_OK)
				break;
			if (strm.avail_out == 0)
				break;
		}
		if (rc == Z_STREAM_END || rc != Z_OK)
			break;
	}
	inflateEnd(&strm);
	if (produced < 8 || rc != Z_OK)
		return 0;
	*got = produced;
	return 1;
}

static int zip_read_entry(int fd, const ZipEntry *e, uint8_t **out, size_t *out_size)
{
	*out = nullptr;
	*out_size = 0;
	if (e->usize > (uint64_t)512 * 1024 * 1024 || e->csize > (uint64_t)512 * 1024 * 1024)
		return 0;
	uint8_t *dst = (uint8_t *)malloc((size_t)e->usize + 1);
	if (!dst)
		return 0;
	if (e->method == 0) {
		if (e->usize && host_pread(fd, dst, (size_t)e->usize, (int64_t)e->data_off) != (ssize_t)e->usize) {
			free(dst);
			return 0;
		}
		*out = dst;
		*out_size = (size_t)e->usize;
		return 1;
	}
	if (e->method != 8) {
		free(dst);
		return 0;
	}
	z_stream zs;
	memset(&zs, 0, sizeof zs);
	zs.next_out = dst;
	zs.avail_out = (uInt)e->usize;
	int r = inflateInit2(&zs, -MAX_WBITS);
	int ok = 0;
	if (r == Z_OK) {
		uint8_t inbuf[32768];
		uint64_t in_off = 0;
		while (e->usize == 0 || zs.avail_out > 0) {
			if (zs.avail_in == 0) {
				if (in_off >= e->csize)
					break;
				size_t chunk = (size_t)(e->csize - in_off);
				if (chunk > sizeof inbuf)
					chunk = sizeof inbuf;
				if (host_pread(fd, inbuf, chunk, (int64_t)(e->data_off + in_off)) != (ssize_t)chunk)
					break;
				in_off += chunk;
				zs.next_in = inbuf;
				zs.avail_in = (uInt)chunk;
			}
			r = inflate(&zs, Z_NO_FLUSH);
			if (r == Z_STREAM_END) {
				ok = (zs.total_out == e->usize);
				break;
			}
			if (r == Z_BUF_ERROR) {
				if (zs.avail_in == 0 && in_off < e->csize)
					continue;
				break;
			}
			if (r != Z_OK)
				break;
			if (zs.avail_out == 0) {
				ok = 1;
				break;
			}
			if (zs.avail_in == 0 && in_off >= e->csize)
				break;
		}
		inflateEnd(&zs);
	}
	if (!ok) {
		free(dst);
		return 0;
	}
	*out = dst;
	*out_size = (size_t)e->usize;
	return 1;
}

/* ---- the memory disk --------------------------------------------------- */
struct VfsNode {
	VfsNode *next;
	char *path;
	size_t path_len;
	uint8_t is_dir;
	uint8_t special; /* 0 file, 1 /dev/null, 2 /dev/random, 3 /dev/zero */
	uint8_t whiteout; /* a file removed from the game zip, hidden here */
	uint32_t mode;
	uint8_t *data;
	size_t size;
	size_t cap;
};

static VfsNode *vfs_nodes = nullptr;
static char vfs_cwd[1024] = "/";

static VfsNode *node_find(const char *path)
{
	for (VfsNode *n = vfs_nodes; n; n = n->next)
		if (strcmp(n->path, path) == 0)
			return n;
	return nullptr;
}

static VfsNode *node_new(const char *path, int is_dir)
{
	VfsNode *n = (VfsNode *)calloc(1, sizeof(VfsNode));
	if (!n)
		return nullptr;
	n->path_len = strlen(path);
	n->path = (char *)malloc(n->path_len + 1);
	if (!n->path) {
		free(n);
		return nullptr;
	}
	memcpy(n->path, path, n->path_len + 1);
	n->is_dir = (uint8_t)is_dir;
	n->mode = is_dir ? 0755 : 0644;
	n->next = vfs_nodes;
	vfs_nodes = n;
	return n;
}

/* A memory node for a path, reviving one that hid a deleted zip file. */
static VfsNode *node_overlay(const char *path, int is_dir)
{
	VfsNode *n = node_find(path);
	if (!n)
		return node_new(path, is_dir);
	free(n->data);
	n->data = nullptr;
	n->size = 0;
	n->cap = 0;
	n->is_dir = (uint8_t)is_dir;
	n->special = 0;
	n->whiteout = 0;
	n->mode = is_dir ? 0755 : 0644;
	return n;
}

static int parent_path(const char *path, char *out, size_t outsz)
{
	size_t len = strlen(path);
	if (len <= 1)
		return 0;
	const char *slash = strrchr(path, '/');
	if (!slash || slash == path) {
		strcpy(out, "/");
		return 1;
	}
	size_t plen = (size_t)(slash - path);
	if (plen >= outsz)
		return 0;
	memcpy(out, path, plen);
	out[plen] = 0;
	return 1;
}

static int lookup_kind(const char *path); /* forward */

static bool parent_is_dir(const char *path)
{
	char parent[1024];
	if (!parent_path(path, parent, sizeof parent))
		return true;
	VfsNode *n = node_find(parent);
	if (n)
		return !n->whiteout && n->is_dir != 0;
	if (archive_is_dir(parent) || zip_is_dir(parent))
		return true;
	return false;
}

static int make_dir_path(const char *path, mode_t mode)
{
	if (lookup_kind(path) != -1)
		return -1;
	if (!parent_is_dir(path))
		return -1;
	VfsNode *n = node_overlay(path, 1);
	if (!n)
		return -1;
	n->mode = mode ? (uint32_t)mode : 0755;
	return 0;
}

static int lookup_kind(const char *path); /* defined below */

/* canonicalize a path into out (which must hold at least 1024 bytes) */
static int normalize_path(const char *path, char *out, size_t outsz)
{
	char tmp[2048];
	if (!path || !*path)
		return -1;
	if (path[0] == '/') {
		if (strlen(path) >= sizeof tmp)
			return -1;
		strcpy(tmp, path);
	} else {
		size_t clen = strlen(vfs_cwd);
		size_t plen = strlen(path);
		if (clen + 1 + plen >= sizeof tmp)
			return -1;
		strcpy(tmp, vfs_cwd);
		if (clen == 0 || tmp[clen - 1] != '/')
			strcat(tmp, "/");
		strcat(tmp, path);
	}
	const char *parts[256];
	int nparts = 0;
	char *p = tmp;
	while (*p) {
		while (*p == '/')
			p++;
		if (!*p)
			break;
		char *start = p;
		while (*p && *p != '/')
			p++;
		if (*p)
			*p++ = 0;
		if (strcmp(start, ".") == 0)
			continue;
		if (strcmp(start, "..") == 0) {
			if (nparts > 0)
				nparts--;
			continue;
		}
		if (nparts >= 256)
			return -1;
		parts[nparts++] = start;
	}
	size_t len = 1;
	for (int i = 0; i < nparts; i++)
		len += strlen(parts[i]) + 1;
	if (len > outsz)
		return -1;
	char *o = out;
	*o++ = '/';
	for (int i = 0; i < nparts; i++) {
		if (i)
			*o++ = '/';
		size_t l = strlen(parts[i]);
		memcpy(o, parts[i], l);
		o += l;
	}
	*o = 0;
	return 0;
}

/* kinds: -1 none, 0 mem file, 1 mem dir, 2 archive file, 3 archive dir,
 * 4 game file, 5 game dir, 6 special dev node */
static int lookup_kind(const char *path)
{
	VfsNode *n = node_find(path);
	if (n) {
		if (n->whiteout)
			return -1;
		if (n->is_dir)
			return 1;
		if (n->special)
			return 6;
		return 0;
	}
	if (strncmp(path, "/game", 5) == 0 && (path[5] == '/' || path[5] == 0)) {
		if (zip_is_dir(path))
			return 5;
		ZipEntry *e = zip_find(path + 6);
		if (e)
			return 4;
		return -1;
	}
	if (path[0] == '/' && (strncmp(path, "/renpy", 6) == 0 || strncmp(path, "/py", 3) == 0 ||
			strcmp(path, "/renpy.py") == 0)) {
		if (archive_is_dir(path))
			return 3;
		const char *key = archive_key(path);
		if (key && pak_find(key))
			return 2;
	}
	return -1;
}

static bool is_readonly_path(const char *path)
{
	return strcmp(path, "/py") == 0 || strncmp(path, "/py/", 4) == 0 ||
		strcmp(path, "/renpy") == 0 || strncmp(path, "/renpy/", 7) == 0 ||
		strcmp(path, "/renpy.py") == 0;
}

/* ---- the descriptor table ---------------------------------------------- */
struct VfsFd {
	uint8_t used;
	uint8_t kind; /* 0 file, 1 dir, 2 devnull, 3 devrandom */
	VfsNode *node; /* memory node, or nullptr for game/archive */
	uint8_t *zip_buf;
	size_t zip_size;
	int zip_entry; /* index in zip_entries */
	uint64_t zip_off; /* for stored zip entries */
	uint8_t zip_stored;
	uint64_t pos;
	int flags;
	int append;
	char dir_path[1024];
	std::vector<std::string> *dir_names;
	size_t dir_index;
};

static VfsFd vfs_fds[256];

static int fd_alloc(void)
{
	for (int i = 3; i < 256; i++)
		if (!vfs_fds[i].used)
			return i;
	return -1;
}

static void fd_close_internal(int fd)
{
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used)
		return;
	VfsFd *f = &vfs_fds[fd];
	if (f->zip_buf)
		free(f->zip_buf);
	delete f->dir_names;
	memset(f, 0, sizeof *f);
	f->used = 0;
}

/* ---- low level file operations ----------------------------------------- */
static int node_resize(VfsNode *n, size_t size)
{
	if (size > n->cap) {
		size_t cap = n->cap ? n->cap : 64;
		while (cap < size)
			cap *= 2;
		uint8_t *d = (uint8_t *)realloc(n->data, cap);
		if (!d)
			return -1;
		if (cap > n->cap)
			memset(d + n->cap, 0, cap - n->cap);
		n->data = d;
		n->cap = cap;
	}
	if (size > n->size)
		memset(n->data + n->size, 0, size - n->size);
	n->size = size;
	return 0;
}

static bool zip_has_file(const char *path)
{
	return strncmp(path, "/game/", 6) == 0 && zip_find(path + 6) != nullptr;
}

/* A write to a file in the mounted zip starts with a copy in a memory node,
 * leaving the archive read-only. */
static int materialize_game_file(const char *path)
{
	if (node_find(path))
		return 0;
	ZipEntry *e = zip_find(path + 6);
	if (!e) {
		errno = ENOENT;
		return -1;
	}
	uint8_t *data = nullptr;
	size_t size = 0;
	if (!zip_read_entry(g_state.game_fd, e, &data, &size)) {
		errno = EIO;
		return -1;
	}
	VfsNode *n = node_overlay(path, 0);
	if (!n) {
		free(data);
		errno = ENOMEM;
		return -1;
	}
	n->data = data;
	n->size = size;
	n->cap = size;
	n->mode = 0644;
	return 0;
}

static ssize_t fd_read(int fd, void *buf, size_t n)
{
	if (fd == 0) {
		return __real_read(0, buf, n);
	}
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	VfsFd *f = &vfs_fds[fd];
	if (f->kind == 1) {
		errno = EISDIR;
		return -1;
	}
	if (f->kind == 2) { /* /dev/null */
		return 0;
	}
	if (f->kind == 3) { /* /dev/random */
		chimera_random_bytes((uint8_t *)buf, n);
		return (ssize_t)n;
	}
	if (f->node) {
		if (f->node->special == 1)
			return 0;
		if (f->node->special == 2) {
			chimera_random_bytes((uint8_t *)buf, n);
			return (ssize_t)n;
		}
		if (f->node->special == 3) {
			memset(buf, 0, n);
			return (ssize_t)n;
		}
		size_t avail = f->pos < f->node->size ? f->node->size - (size_t)f->pos : 0;
		if (n > avail)
			n = avail;
		if (n)
			memcpy(buf, f->node->data + f->pos, n);
		f->pos += n;
		return (ssize_t)n;
	}
	if (f->zip_buf) {
		size_t avail = f->pos < f->zip_size ? f->zip_size - (size_t)f->pos : 0;
		if (n > avail)
			n = avail;
		if (n)
			memcpy(buf, f->zip_buf + f->pos, n);
		f->pos += n;
		return (ssize_t)n;
	}
	if (f->zip_entry >= 0) {
		ZipEntry *e = &zip_entries[f->zip_entry];
		size_t avail = f->pos < e->usize ? (size_t)(e->usize - f->pos) : 0;
		if (n > avail)
			n = avail;
		if (!n)
			return 0;
		ssize_t r = host_pread(g_state.game_fd, buf, n, (int64_t)(e->data_off + f->pos));
		if (r > 0)
			f->pos += (uint64_t)r;
		return r;
	}
	errno = EBADF;
	return -1;
}

static ssize_t fd_write(int fd, const void *buf, size_t n)
{
	if (fd == 1 || fd == 2) {
		return __real_write(fd, buf, n);
	}
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	VfsFd *f = &vfs_fds[fd];
	if (f->kind == 1) {
		errno = EISDIR;
		return -1;
	}
	if (f->kind == 2)
		return (ssize_t)n;
	if (f->kind == 3)
		return (ssize_t)n;
	if (f->zip_entry >= 0 && !f->zip_buf) {
		errno = EROFS;
		return -1;
	}
	if (!f->node) {
		errno = EBADF;
		return -1;
	}
	if (f->node->special)
		return (ssize_t)n;
	if (f->node->mode & 0444) {
		/* memory nodes are writable even with a read mode; /game is not a node */
	}
	if (f->append)
		f->pos = f->node->size;
	size_t end = (size_t)f->pos + n;
	if (node_resize(f->node, end) < 0) {
		errno = ENOMEM;
		return -1;
	}
	if (n)
		memcpy(f->node->data + f->pos, buf, n);
	f->pos += n;
	return (ssize_t)n;
}

static int vfs_open_path(const char *rawpath, int flags, mode_t mode)
{
	char path[1024];
	if (normalize_path(rawpath, path, sizeof path) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	int kind = lookup_kind(path);
	int creating = (flags & O_CREAT) != 0;
	int writing = (flags & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC | O_APPEND)) != 0;
	if (kind == -1) {
		if (!creating) {
			errno = ENOENT;
			return -1;
		}
		if (is_readonly_path(path)) {
			errno = EROFS;
			return -1;
		}
		if (!parent_is_dir(path)) {
			errno = ENOENT;
			return -1;
		}
		if (flags & O_DIRECTORY) {
			errno = ENOTDIR;
			return -1;
		}
		VfsNode *n = node_overlay(path, 0);
		if (!n) {
			errno = ENOMEM;
			return -1;
		}
		n->mode = mode ? (uint32_t)mode : 0644;
		kind = 0;
	}
	if (kind == 4 && writing) {
		if (materialize_game_file(path) < 0)
			return -1;
		kind = 0;
	}
	if (kind == 1 || kind == 3 || kind == 5) {
		if ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC | O_APPEND))) {
			errno = EISDIR;
			return -1;
		}
		int idx = fd_alloc();
		if (idx < 0) {
			errno = EMFILE;
			return -1;
		}
		VfsFd *f = &vfs_fds[idx];
		memset(f, 0, sizeof *f);
		f->used = 1;
		f->kind = 1;
		f->flags = flags;
		f->zip_entry = -1;
		strncpy(f->dir_path, path, sizeof f->dir_path - 1);
		return idx;
	}
	if ((flags & (O_WRONLY | O_RDWR | O_CREAT | O_TRUNC | O_APPEND)) && is_readonly_path(path)) {
		errno = EROFS;
		return -1;
	}
	if (kind == 6) {
		VfsNode *n = node_find(path);
		int idx = fd_alloc();
		if (idx < 0) {
			errno = EMFILE;
			return -1;
		}
		VfsFd *f = &vfs_fds[idx];
		memset(f, 0, sizeof *f);
		f->used = 1;
		f->kind = n && n->special == 1 ? 2 : (n && n->special == 2 ? 3 : 0);
		f->node = n;
		f->zip_entry = -1;
		f->flags = flags;
		f->append = (flags & O_APPEND) != 0;
		return idx;
	}
	if (kind == 0) {
		if ((flags & O_TRUNC) && (flags & (O_WRONLY | O_RDWR))) {
			VfsNode *n = node_find(path);
			if (n && !n->special) {
				n->size = 0;
			}
		}
		int idx = fd_alloc();
		if (idx < 0) {
			errno = EMFILE;
			return -1;
		}
		VfsFd *f = &vfs_fds[idx];
		memset(f, 0, sizeof *f);
		f->used = 1;
		f->kind = 0;
		f->node = node_find(path);
		f->zip_entry = -1;
		f->flags = flags;
		f->append = (flags & O_APPEND) != 0;
		if (flags & O_APPEND)
			f->pos = f->node ? f->node->size : 0;
		return idx;
	}
	if (kind == 2) {
		const char *key = archive_key(path);
		const PakEntry *e = key ? pak_find(key) : nullptr;
		if (!e) {
			errno = ENOENT;
			return -1;
		}
		uint8_t *raw = (uint8_t *)malloc(e->usize + 1);
		if (!raw) {
			errno = ENOMEM;
			return -1;
		}
		const uint8_t *src = chimera_runtime_pak_start + e->offset;
		if (e->csize == e->usize) {
			memcpy(raw, src, e->usize);
		} else {
			uLongf destlen = e->usize;
			if (uncompress(raw, &destlen, src, e->csize) != Z_OK || destlen != e->usize) {
				free(raw);
				errno = EIO;
				return -1;
			}
		}
		int idx = fd_alloc();
		if (idx < 0) {
			free(raw);
			errno = EMFILE;
			return -1;
		}
		VfsFd *f = &vfs_fds[idx];
		memset(f, 0, sizeof *f);
		f->used = 1;
		f->kind = 0;
		f->zip_buf = raw;
		f->zip_size = e->usize;
		f->zip_entry = -1;
		f->flags = flags;
		return idx;
	}
	if (kind == 4) {
		ZipEntry *e = zip_find(path + 6);
		if (!e) {
			errno = ENOENT;
			return -1;
		}
		int idx = fd_alloc();
		if (idx < 0) {
			errno = EMFILE;
			return -1;
		}
		VfsFd *f = &vfs_fds[idx];
		memset(f, 0, sizeof *f);
		f->used = 1;
		f->kind = 0;
		f->zip_entry = (int)(e - zip_entries);
		f->zip_stored = (e->method == 0);
		f->flags = flags;
		if (e->method == 8) {
			uint8_t *raw = nullptr;
			size_t rawsize = 0;
			if (!zip_read_entry(g_state.game_fd, e, &raw, &rawsize)) {
				f->used = 0;
				errno = EIO;
				return -1;
			}
			f->zip_buf = raw;
			f->zip_size = rawsize;
			f->zip_entry = -1;
		}
		return idx;
	}
	errno = ENOENT;
	return -1;
}

static int stat_path(const char *rawpath, struct stat *st)
{
	char path[1024];
	if (normalize_path(rawpath, path, sizeof path) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	int kind = lookup_kind(path);
	if (kind == -1) {
		errno = ENOENT;
		return -1;
	}
	memset(st, 0, sizeof *st);
	int64_t sec;
	int32_t nsec;
	chimera_now_timespec(&sec, &nsec);
	st->st_dev = 1;
	st->st_ino = 1;
	st->st_uid = 1000;
	st->st_gid = 1000;
	st->st_blksize = 4096;
	st->st_atim.tv_sec = (time_t)sec;
	st->st_atim.tv_nsec = nsec;
	st->st_mtim = st->st_atim;
	st->st_ctim = st->st_atim;
	if (kind == 1 || kind == 3 || kind == 5) {
		st->st_mode = S_IFDIR | 0755;
		st->st_nlink = 2;
		return 0;
	}
	if (kind == 0 || kind == 6) {
		VfsNode *n = node_find(path);
		st->st_mode = S_IFREG | (n ? (n->mode & 0777) : 0644);
		st->st_nlink = 1;
		st->st_size = n ? (off_t)n->size : 0;
		if (kind == 6)
			st->st_size = 0;
		st->st_blocks = (st->st_size + 511) / 512;
		return 0;
	}
	if (kind == 2) {
		const char *key = archive_key(path);
		const PakEntry *e = key ? pak_find(key) : nullptr;
		st->st_mode = S_IFREG | 0444;
		st->st_nlink = 1;
		st->st_size = e ? (off_t)e->usize : 0;
		st->st_blocks = (st->st_size + 511) / 512;
		return 0;
	}
	if (kind == 4) {
		ZipEntry *e = zip_find(path + 6);
		st->st_mode = S_IFREG | 0444;
		st->st_nlink = 1;
		st->st_size = e ? (off_t)e->usize : 0;
		st->st_blocks = (st->st_size + 511) / 512;
		return 0;
	}
	errno = ENOENT;
	return -1;
}

/* ---- directory listing ------------------------------------------------- */
static void add_unique(std::vector<std::string> &names, const std::string &s)
{
	if (s.empty())
		return;
	for (const auto &n : names)
		if (n == s)
			return;
	names.push_back(s);
}

static void list_dir(const char *path, std::vector<std::string> &names)
{
	size_t plen = strlen(path);
	std::string pre = path;
	if (pre.back() != '/')
		pre += '/';
	for (VfsNode *n = vfs_nodes; n; n = n->next) {
		if (n->whiteout || n->path_len <= pre.size() || strncmp(n->path, pre.c_str(), pre.size()) != 0)
			continue;
		const char *rest = n->path + pre.size();
		if (strchr(rest, '/'))
			continue;
		add_unique(names, std::string(rest));
	}
	if (strcmp(path, "/") == 0 || strcmp(path, "/game") == 0 || strncmp(path, "/game/", 6) == 0)
		zip_add_children(path, names);
	else if (strcmp(path, "/") == 0 || strcmp(path, "/renpy") == 0 || strcmp(path, "/py") == 0 ||
			strncmp(path, "/renpy/", 7) == 0 || strncmp(path, "/py/", 4) == 0)
		archive_add_children(path, names);
	if (strcmp(path, "/renpy") == 0 || strcmp(path, "/py") == 0 ||
			strncmp(path, "/renpy/", 7) == 0 || strncmp(path, "/py/", 4) == 0)
		archive_add_children(path, names);
	if (strcmp(path, "/") == 0)
		archive_add_children("/", names);
	std::sort(names.begin(), names.end());
	names.erase(std::unique(names.begin(), names.end()), names.end());
	for (auto it = names.begin(); it != names.end();) {
		char child[2048];
		if (strcmp(path, "/") == 0)
			snprintf(child, sizeof child, "/%s", it->c_str());
		else
			snprintf(child, sizeof child, "%s/%s", path, it->c_str());
		VfsNode *n = node_find(child);
		if (n && n->whiteout)
			it = names.erase(it);
		else
			++it;
	}
	(void)plen;
}

static int fd_stat(int fd, struct stat *st)
{
	if (fd == 0 || fd == 1 || fd == 2) {
		memset(st, 0, sizeof *st);
		int64_t sec;
		int32_t nsec;
		chimera_now_timespec(&sec, &nsec);
		st->st_mode = (fd == 0 ? S_IFCHR : S_IFCHR) | 0600;
		st->st_dev = 1;
		st->st_ino = 1;
		st->st_nlink = 1;
		st->st_atim.tv_sec = (time_t)sec;
		st->st_atim.tv_nsec = nsec;
		st->st_mtim = st->st_atim;
		st->st_ctim = st->st_atim;
		return 0;
	}
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	VfsFd *f = &vfs_fds[fd];
	if (f->kind == 1) {
		char p[1024];
		strncpy(p, f->dir_path, sizeof p - 1);
		p[sizeof p - 1] = 0;
		return stat_path(p, st);
	}
	if (f->node)
		return stat_path(f->node->path, st);
	if (f->zip_buf || f->zip_entry >= 0) {
		memset(st, 0, sizeof *st);
		int64_t sec;
		int32_t nsec;
		chimera_now_timespec(&sec, &nsec);
		st->st_mode = S_IFREG | 0444;
		st->st_dev = 1;
		st->st_ino = 1;
		st->st_nlink = 1;
		st->st_blksize = 4096;
		st->st_size = (off_t)(f->zip_buf ? f->zip_size : zip_entries[f->zip_entry].usize);
		st->st_blocks = (st->st_size + 511) / 512;
		st->st_atim.tv_sec = (time_t)sec;
		st->st_atim.tv_nsec = nsec;
		st->st_mtim = st->st_atim;
		st->st_ctim = st->st_atim;
		return 0;
	}
	errno = EBADF;
	return -1;
}

/* ---- the public VFS pieces --------------------------------------------- */
void chimera_vfs_reset(void)
{
	pak_entries = nullptr;
	pak_count = 0;
	vfs_nodes = nullptr;
	zip_entries = nullptr;
	zip_count = 0;
	vfs_has_game = 0;
	vfs_error_buf[0] = 0;
	strcpy(vfs_cwd, "/");
	memset(vfs_fds, 0, sizeof vfs_fds);
	g_state.game_fd = -1;
	g_state.game_fd_valid = 0;
	g_state.game_entries = 0;
	make_dir_path("/", 0755);
	make_dir_path("/user", 0755);
	make_dir_path("/user/logs", 0755);
	make_dir_path("/tmp", 0777);
	make_dir_path("/dev", 0755);
	VfsNode *n = node_new("/game", 1);
	if (n)
		n->mode = 0555;
	make_dir_path("/renpy", 0755);
	make_dir_path("/py", 0755);
	n = node_new("/dev/null", 0);
	if (n) { n->special = 1; n->mode = 0666; }
	n = node_new("/dev/random", 0);
	if (n) { n->special = 2; n->mode = 0444; }
	n = node_new("/dev/urandom", 0);
	if (n) { n->special = 2; n->mode = 0444; }
	n = node_new("/dev/zero", 0);
	if (n) { n->special = 3; n->mode = 0444; }
}

const char *chimera_vfs_load_error(void)
{
	return vfs_error_buf;
}

int chimera_vfs_has_game(void)
{
	return vfs_has_game;
}

int chimera_vfs_init_game(const char *slot_name)
{
	if (!slot_name || !*slot_name) {
		snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.no_game");
		return 0;
	}
	const char *base = strrchr(slot_name, '/');
	const char *bs = strrchr(slot_name, '\\');
	if (bs && (!base || bs > base))
		base = bs;
	base = base ? base + 1 : slot_name;
	int fd = __real_open(base, O_RDONLY);
	if (fd < 0) {
		snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.game_not_opened\x1f%s", base);
		return 0;
	}
	ZipEntry *ents = nullptr;
	uint32_t count = 0;
	if (!parse_zip(fd, &ents, &count)) {
		__real_close(fd);
		snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.game_not_zip\x1f%s", base);
		return 0;
	}
	zip_entries = ents;
	zip_count = count;
	g_state.game_fd = fd;
	g_state.game_fd_valid = 1;
	g_state.game_entries = count;
	vfs_has_game = 1;
	return 1;
}

static int put_file_data(const char *path, const uint8_t *data, size_t size)
{
	char parent[1024];
	std::string cur;
	/* make intermediate directories in /user (or another memory tree) */
	const char *p = path;
	if (*p == '/')
		p++;
	std::string acc = "/";
	while (*p) {
		const char *slash = strchr(p, '/');
		if (!slash)
			break;
		acc.append(p, slash - p);
		if (lookup_kind(acc.c_str()) == -1)
			make_dir_path(acc.c_str(), 0755);
		acc += '/';
		p = slash + 1;
	}
	(void)parent;
	(void)cur;
	int kind = lookup_kind(path);
	if (kind == 4 || kind == 2 || kind == 5 || kind == 3)
		return -1;
	if (kind == 1)
		return -1;
	VfsNode *n = node_find(path);
	if (!n) {
		if (!parent_is_dir(path))
			return -1;
		n = node_new(path, 0);
		if (!n)
			return -1;
	}
	if (node_resize(n, size) < 0)
		return -1;
	if (size)
		memcpy(n->data, data, size);
	return 0;
}

static bool good_save_name(const char *name)
{
	if (!name || !*name || name[0] == '/' || strchr(name, '\\'))
		return false;
	const char *p = name;
	while (*p) {
		const char *slash = strchr(p, '/');
		size_t len = slash ? (size_t)(slash - p) : strlen(p);
		if (len == 0)
			return false;
		if ((len == 1 && p[0] == '.') || (len == 2 && p[0] == '.' && p[1] == '.'))
			return false;
		if (!slash)
			break;
		p = slash + 1;
	}
	return true;
}

int chimera_vfs_seed_savedata(void)
{
	int count = chimera_slot_count("savedata");
	for (int i = 0; i < count; i++) {
		char name[512];
		if (!chimera_slot_name("savedata", i, name, sizeof name))
			continue;
		const char *base = strrchr(name, '/');
		const char *bs = strrchr(name, '\\');
		if (bs && (!base || bs > base))
			base = bs;
		base = base ? base + 1 : name;
		uint8_t *data = nullptr;
		size_t size = 0;
		if (!chimera_host_read_file(base, &data, &size)) {
			snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.save_unreadable\x1f%s", base);
			return 0;
		}
		const char *dot = strrchr(base, '.');
		int is_zip = dot && (strcasecmp(dot, ".zip") == 0);
		std::string userpath = std::string("/user/") + base;
		if (!is_zip) {
			int r = put_file_data(userpath.c_str(), data, size);
			free(data);
			if (r < 0) {
				snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.save_unreadable\x1f%s", base);
				return 0;
			}
			continue;
		}
		free(data);
		int fd = __real_open(base, O_RDONLY);
		if (fd < 0) {
			snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.save_unreadable\x1f%s", base);
			return 0;
		}
		ZipEntry *ents = nullptr;
		uint32_t nents = 0;
		if (!parse_zip(fd, &ents, &nents)) {
			__real_close(fd);
			snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.save_not_zip\x1f%s", base);
			return 0;
		}
		for (uint32_t j = 0; j < nents; j++) {
			if (!good_save_name(ents[j].name)) {
				snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.save_bad_name\x1f%s\x1f%s", base, ents[j].name);
				free_zip_entries(ents, nents);
				__real_close(fd);
				return 0;
			}
			uint8_t *content = nullptr;
			size_t csize = 0;
			if (!zip_read_entry(fd, &ents[j], &content, &csize)) {
				snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.save_unreadable\x1f%s", base);
				free_zip_entries(ents, nents);
				__real_close(fd);
				return 0;
			}
			std::string target = std::string("/user/") + ents[j].name;
			int r = put_file_data(target.c_str(), content, csize);
			free(content);
			if (r < 0) {
				snprintf(vfs_error_buf, sizeof vfs_error_buf, "error.save_unreadable\x1f%s", base);
				free_zip_entries(ents, nents);
				__real_close(fd);
				return 0;
			}
		}
		free_zip_entries(ents, nents);
		__real_close(fd);
	}
	return 1;
}

/* ---- detection: the script generation and the archive generation -------- */
/* the marker Ren'Py 8.6 (SDL3) adds to a script's data: the parsed
 * expressions table's key in the pickled data dict. payload_find skips by
 * memchr on the pattern's first byte; the scan runs over whole script data. */
static int payload_find(const uint8_t *p, size_t n, const uint8_t *pat, size_t plen)
{
	if (plen == 0 || n < plen)
		return -1;
	size_t i = 0;
	while (i + plen <= n) {
		const uint8_t *q = (const uint8_t *)memchr(p + i, pat[0], n - i - plen + 1);
		if (!q)
			return -1;
		size_t at = (size_t)(q - p);
		if (plen == 1 || memcmp(q + 1, pat + 1, plen - 1) == 0)
			return (int)at;
		i = at + 1;
	}
	return -1;
}

static int payload_has_u32(const uint8_t *p, size_t n, uint32_t v)
{
	uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
	return payload_find(p, n, b, 4) >= 0;
}

static int payload_has(const uint8_t *p, size_t n, const uint8_t *pat, size_t plen)
{
	return payload_find(p, n, pat, plen) >= 0;
}

/* Python 2 pickles write str values as BINSTRING/SHORT_BINSTRING (T/U).
 * Ren'Py 8.0-8.4 still used Python 2's protocol 2 for Python 3 pickles, where
 * str is BINUNICODE (X) and bytes go through _codecs.encode; only the Python 2
 * string opcodes make an RPC2 script a Ren'Py 7.x one. Walk the protocol-2
 * opcodes so bytes inside string arguments are not mistaken for opcodes. */
static int payload_is_python2(const uint8_t *p, size_t n)
{
	if (n < 3 || p[0] != 0x80 || p[1] != 0x02)
		return 0;
	size_t i = 2;
	while (i < n) {
		uint8_t op = p[i++];
		size_t skip = 0;
		switch (op) {
		case 0x80: case 0x82: case 0x68: case 0x71: case 0x4b: /* PROTO EXT1 BINGET BINPUT BININT1 */
			skip = 1;
			break;
		case 0x83: case 0x4d: /* EXT2 BININT2 */
			skip = 2;
			break;
		case 0x84: case 0x4a: case 0x6a: case 0x72: /* EXT4 BININT LONG_BINGET LONG_BINPUT */
			skip = 4;
			break;
		case 0x47: /* BINFLOAT */
			skip = 8;
			break;
		case 0x54: case 0x55: /* BINSTRING, SHORT_BINSTRING: Python 2 str */
			return 1;
		case 0x58: case 0x8b: { /* BINUNICODE, LONG4 */
			if (i + 4 > n)
				return 0;
			uint32_t len = rd32(p + i);
			if (len > n - i - 4)
				return 0;
			skip = 4 + (size_t)len;
			break;
		}
		case 0x8a: { /* LONG1 */
			if (i >= n)
				return 0;
			skip = 1 + (size_t)p[i];
			break;
		}
		case 0x46: case 0x49: case 0x4c: case 0x50:
		case 0x53: case 0x56: case 0x67: case 0x70: { /* newline-terminated argument */
			const uint8_t *nl = (const uint8_t *)memchr(p + i, '\n', n - i);
			if (!nl)
				return 0;
			if (op == 0x53) /* STRING: Python 2 str */
				return 1;
			i = (size_t)(nl - p) + 1;
			continue;
		}
		case 0x63: case 0x69: { /* GLOBAL, INST: two newline-terminated strings */
			for (int k = 0; k < 2; k++) {
				const uint8_t *nl = (const uint8_t *)memchr(p + i, '\n', n - i);
				if (!nl)
					return 0;
				i = (size_t)(nl - p) + 1;
			}
			continue;
		}
		case 0x81: case 0x85: case 0x86: case 0x87: case 0x88: case 0x89:
		case 0x4e: case 0x5d: case 0x61: case 0x65: case 0x6c: case 0x29:
		case 0x74: case 0x7d: case 0x64: case 0x73: case 0x75: case 0x30:
		case 0x32: case 0x28: case 0x31: case 0x52: case 0x62: case 0x6f:
		case 0x51: /* NEWOBJ TUPLE1-3 NEWTRUE NEWFALSE NONE EMPTY_LIST APPEND
			    * APPENDS LIST EMPTY_TUPLE TUPLE EMPTY_DICT DICT SETITEM
			    * SETITEMS POP DUP MARK POP_MARK REDUCE BUILD OBJ BINPERSID */
			skip = 0;
			break;
		case 0x2e: /* STOP */
			return 0;
		default:
			return 0;
		}
		if (skip > n - i)
			return 0;
		i += skip;
	}
	return 0;
}

static int payload_is_86(const uint8_t *p, size_t n)
{
	static const uint8_t k1[] = {0x8c, 0x0b, 'e', 'x', 'p', 'r', 'e', 's', 's', 'i', 'o', 'n', 's'};
	static const uint8_t k2[] = {'X', 0x0b, 0x00, 0x00, 0x00, 'e', 'x', 'p', 'r', 'e', 's', 's', 'i', 'o', 'n', 's'};
	static const uint8_t stmts[] = {'r', 'e', 'n', 'p', 'y', '.'};
	/* The data dict is serialized before the statement list. Ren'Py 8.6
	 * adds an "expressions" key to that dict; 8.5 scripts also contain the
	 * word inside ATL statement objects, but only after "renpy." has
	 * appeared in the statement list. */
	int expr = payload_find(p, n, k1, sizeof k1);
	int other = payload_find(p, n, k2, sizeof k2);
	if (expr < 0 || (other >= 0 && other < expr))
		expr = other;
	if (expr < 0)
		return 0;
	int first_stmt = payload_find(p, n, stmts, sizeof stmts);
	return first_stmt < 0 || expr < first_stmt;
}

int chimera_vfs_scan_generation(char *err, size_t errsz)
{
	int saw_script = 0;
	std::vector<uint8_t> payload;
	for (uint32_t i = 0; i < zip_count; i++) {
		const char *n = zip_entries[i].name;
		size_t len = strlen(n);
		if (len > 5 && strcmp(n + len - 5, ".rpyc") == 0) {
			saw_script = 1;
			uint8_t *data = nullptr;
			size_t size = 0;
			if (!zip_read_entry(g_state.game_fd, &zip_entries[i], &data, &size))
				continue;
			if (size < 10 || memcmp(data, "RENPY RPC2", 10) != 0) {
				/* legacy compressed .rpyc: Ren'Py 7.x and earlier, or a
				 * compiled script from before the RPC2 header */
				free(data);
				if (err) snprintf(err, errsz, "error.renpy_old\x1f%s", n);
				return 0;
			}
			int new_game = 0, old_game = 0;
			uint32_t s_start[3] = {0, 0, 0};
			uint32_t s_clen[3] = {0, 0, 0};
			uint8_t s_have[3] = {0, 0, 0};
			uint32_t pos = 10;
			while (pos + 12 <= size) {
				uint32_t slot = rd32(data + pos);
				uint32_t start = rd32(data + pos + 4);
				uint32_t clen = rd32(data + pos + 8);
				if (slot == 0)
					break;
				if ((slot == 1 || slot == 2) && start + clen <= size) {
					s_have[slot] = 1;
					s_start[slot] = start;
					s_clen[slot] = clen;
				}
				pos += 12;
			}
			/* Ren'Py loads slot 2 first and falls back to slot 1. */
			for (int want = 2; want >= 1; want--) {
				if (!s_have[want])
					continue;
				size_t cap = (size_t)size * 8 + 1024;
				if (payload.size() < cap)
					payload.resize(cap);
				uLongf dlen = (uLongf)payload.size();
				int r = uncompress(payload.data(), &dlen, data + s_start[want], s_clen[want]);
				if (r != Z_OK)
					continue;
				const uint8_t *out = payload.data();
				/* Python 2 pickles with protocol 2 (Ren'Py 7.x);
				 * Python 3 with protocol 5 (Ren'Py 8.x) */
				if (dlen >= 2 && out[0] == 0x80 && out[1] == 0x02 && payload_is_python2(out, (size_t)dlen))
					old_game = 1;
				if (payload_is_86(out, dlen))
					new_game = 1;
				if (payload_has_u32(out, dlen, 5004000u) || payload_has_u32(out, dlen, 5006000u))
					new_game = 1;
				break;
			}
			free(data);
			if (new_game) {
				if (err) snprintf(err, errsz, "error.renpy_new\x1f%s", n);
				return 0;
			}
			if (old_game) {
				if (err) snprintf(err, errsz, "error.renpy_old\x1f%s", n);
				return 0;
			}
		} else if (len > 5 && strcmp(n + len - 5, ".rpymc") == 0) {
			saw_script = 1;
		} else if (len > 4 && strcmp(n + len - 4, ".rpa") == 0) {
			uint8_t hdr[40];
			ZipEntry *e = &zip_entries[i];
			size_t hlen = 0;
			int got = e->usize >= 8 &&
				zip_read_prefix_entry(g_state.game_fd, e, hdr,
					(size_t)(e->usize < sizeof hdr ? e->usize : sizeof hdr), &hlen) &&
				hlen >= 8;
			if (got && memcmp(hdr, "RPA-", 4) == 0) {
				int known = memcmp(hdr, "RPA-3.0 ", 8) == 0 || memcmp(hdr, "RPA-2.0 ", 8) == 0;
				if (!known) {
					if (err) snprintf(err, errsz, "error.rpa_version\x1f%s", n);
					return 0;
				}
			}
		}
	}
	if (!saw_script) {
		if (err) snprintf(err, errsz, "error.no_scripts");
		return 0;
	}
	return 1;
}

/* ---- savedata export --------------------------------------------------- */
static std::vector<std::string> savedata_paths;
static std::vector<VfsNode *> savedata_nodes;

int chimera_savedata_count(void)
{
	savedata_paths.clear();
	savedata_nodes.clear();
	for (VfsNode *n = vfs_nodes; n; n = n->next) {
		if (n->is_dir || n->special)
			continue;
		if (strncmp(n->path, "/user/", 6) != 0)
			continue;
		savedata_paths.push_back(std::string(n->path + 6));
		savedata_nodes.push_back(n);
	}
	std::vector<size_t> order(savedata_paths.size());
	for (size_t i = 0; i < order.size(); i++)
		order[i] = i;
	std::sort(order.begin(), order.end(), [](size_t a, size_t b) { return savedata_paths[a] < savedata_paths[b]; });
	std::vector<std::string> p2;
	std::vector<VfsNode *> n2;
	for (size_t i : order) {
		p2.push_back(savedata_paths[i]);
		n2.push_back(savedata_nodes[i]);
	}
	savedata_paths.swap(p2);
	savedata_nodes.swap(n2);
	return (int)savedata_paths.size();
}

const char *chimera_savedata_name(int i)
{
	if (i < 0 || i >= (int)savedata_paths.size())
		return "";
	return savedata_paths[i].c_str();
}

int64_t chimera_savedata_size(int i)
{
	if (i < 0 || i >= (int)savedata_nodes.size())
		return 0;
	return (int64_t)savedata_nodes[i]->size;
}

const uint8_t *chimera_savedata_buffer(int i)
{
	if (i < 0 || i >= (int)savedata_nodes.size())
		return nullptr;
	return savedata_nodes[i]->data;
}

/* ---- the wrapped C library calls --------------------------------------- */

static int wrap_dup_real(int fd)
{
	return __real_dup(fd);
}

extern "C" {

int __wrap_open(const char *path, int flags, ...)
{
	mode_t mode = 0666;
	if (flags & (O_CREAT | O_TMPFILE)) {
		va_list ap;
		va_start(ap, flags);
		mode = (mode_t)va_arg(ap, int);
		va_end(ap);
	}
	if ((flags & 3) == O_RDONLY && path && strcmp(path, "/dev/null") == 0)
		;
	return vfs_open_path(path, flags, mode);
}

int __wrap_openat(int dirfd, const char *path, int flags, ...)
{
	mode_t mode = 0666;
	if (flags & (O_CREAT | O_TMPFILE)) {
		va_list ap;
		va_start(ap, flags);
		mode = (mode_t)va_arg(ap, int);
		va_end(ap);
	}
	if (dirfd != AT_FDCWD) {
		if (dirfd < 3 || dirfd >= 256 || !vfs_fds[dirfd].used || vfs_fds[dirfd].kind != 1) {
			errno = EBADF;
			return -1;
		}
		char full[2048];
		snprintf(full, sizeof full, "%s/%s", vfs_fds[dirfd].dir_path, path);
		return vfs_open_path(full, flags, mode);
	}
	return vfs_open_path(path, flags, mode);
}

#ifdef __GLIBC__
int __wrap_open64(const char *path, int flags, ...)
{
	mode_t mode = 0666;
	if (flags & (O_CREAT | O_TMPFILE)) {
		va_list ap;
		va_start(ap, flags);
		mode = (mode_t)va_arg(ap, int);
		va_end(ap);
	}
	return vfs_open_path(path, flags, mode);
}
int __wrap_openat64(int dirfd, const char *path, int flags, ...)
{
	mode_t mode = 0666;
	if (flags & (O_CREAT | O_TMPFILE)) {
		va_list ap;
		va_start(ap, flags);
		mode = (mode_t)va_arg(ap, int);
		va_end(ap);
	}
	/* replay __wrap_openat's dirfd handling with the captured mode */
	if (dirfd != AT_FDCWD) {
		if (dirfd < 3 || dirfd >= 256 || !vfs_fds[dirfd].used || vfs_fds[dirfd].kind != 1) {
			errno = EBADF;
			return -1;
		}
		char full[2048];
		snprintf(full, sizeof full, "%s/%s", vfs_fds[dirfd].dir_path, path);
		return vfs_open_path(full, flags, mode);
	}
	return vfs_open_path(path, flags, mode);
}
int __wrap___open_2(const char *path, int flags)
{
	return vfs_open_path(path, flags, 0666);
}
int __wrap___open64_2(const char *path, int flags)
{
	return vfs_open_path(path, flags, 0666);
}
#endif

int __wrap_close(int fd)
{
	if (fd == 0 || fd == 1 || fd == 2)
		return __real_close(fd);
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	fd_close_internal(fd);
	return 0;
}

ssize_t __wrap_read(int fd, void *buf, size_t n)
{
	return fd_read(fd, buf, n);
}

ssize_t __wrap___read_chk(int fd, void *buf, size_t n, size_t buflen)
{
	(void)buflen;
	return fd_read(fd, buf, n);
}

ssize_t __wrap_write(int fd, const void *buf, size_t n)
{
	return fd_write(fd, buf, n);
}

ssize_t __wrap_pread(int fd, void *buf, size_t n, off_t off)
{
	if (fd == 0 || fd == 1 || fd == 2)
		return -1;
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	VfsFd *f = &vfs_fds[fd];
	uint64_t save = f->pos;
	f->pos = (uint64_t)off;
	ssize_t r = fd_read(fd, buf, n);
	f->pos = save;
	return r;
}

ssize_t __wrap_pwrite(int fd, const void *buf, size_t n, off_t off)
{
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	VfsFd *f = &vfs_fds[fd];
	uint64_t save = f->pos;
	f->pos = (uint64_t)off;
	ssize_t r = fd_write(fd, buf, n);
	f->pos = save;
	return r;
}

#ifdef __GLIBC__
ssize_t __wrap_pread64(int fd, void *buf, size_t n, off64_t off)
{
	return __wrap_pread(fd, buf, n, (off_t)off);
}
ssize_t __wrap_pwrite64(int fd, const void *buf, size_t n, off64_t off)
{
	return __wrap_pwrite(fd, buf, n, (off_t)off);
}
#endif

off_t __wrap_lseek(int fd, off_t off, int whence)
{
	if (fd == 0 || fd == 1 || fd == 2) {
		errno = ESPIPE;
		return -1;
	}
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	VfsFd *f = &vfs_fds[fd];
	if (f->kind == 1 || f->kind == 2 || f->kind == 3) {
		errno = ESPIPE;
		return -1;
	}
	int64_t base = 0;
	int64_t maxsize = 0;
	if (f->node) {
		maxsize = (int64_t)f->node->size;
	} else if (f->zip_buf) {
		maxsize = (int64_t)f->zip_size;
	} else if (f->zip_entry >= 0) {
		maxsize = (int64_t)zip_entries[f->zip_entry].usize;
	}
	switch (whence) {
	case SEEK_SET: base = 0; break;
	case SEEK_CUR: base = (int64_t)f->pos; break;
	case SEEK_END: base = maxsize; break;
	default: errno = EINVAL; return -1;
	}
	int64_t np = base + (int64_t)off;
	if (np < 0) {
		errno = EINVAL;
		return -1;
	}
	f->pos = (uint64_t)np;
	return (off_t)np;
}

#ifdef __GLIBC__
off64_t __wrap_lseek64(int fd, off64_t off, int whence)
{
	return (off64_t)__wrap_lseek(fd, (off_t)off, whence);
}
#endif

int __wrap_stat(const char *path, struct stat *st)
{
	return stat_path(path, st);
}

int __wrap_lstat(const char *path, struct stat *st)
{
	return stat_path(path, st);
}

int __wrap_fstat(int fd, struct stat *st)
{
	return fd_stat(fd, st);
}

int __wrap_fstatat(int dirfd, const char *path, struct stat *st, int flags)
{
	(void)flags;
	if (dirfd == AT_FDCWD)
		return stat_path(path, st);
	if (dirfd < 3 || dirfd >= 256 || !vfs_fds[dirfd].used || vfs_fds[dirfd].kind != 1) {
		errno = EBADF;
		return -1;
	}
	char full[2048];
	snprintf(full, sizeof full, "%s/%s", vfs_fds[dirfd].dir_path, path);
	return stat_path(full, st);
}

int __wrap_newfstatat(int dirfd, const char *path, struct stat *st, int flags)
{
	return __wrap_fstatat(dirfd, path, st, flags);
}

int __wrap___xstat(int ver, const char *path, struct stat *st)
{
	(void)ver;
	return stat_path(path, st);
}

int __wrap___lxstat(int ver, const char *path, struct stat *st)
{
	(void)ver;
	return stat_path(path, st);
}

int __wrap___fxstat(int ver, int fd, struct stat *st)
{
	(void)ver;
	return fd_stat(fd, st);
}

#ifdef __GLIBC__
static void copy_stat64(struct stat64 *st, const struct stat *s)
{
	memset(st, 0, sizeof *st);
	st->st_dev = s->st_dev;
	st->st_ino = s->st_ino;
	st->st_mode = s->st_mode;
	st->st_nlink = s->st_nlink;
	st->st_uid = s->st_uid;
	st->st_gid = s->st_gid;
	st->st_size = s->st_size;
	st->st_blksize = s->st_blksize;
	st->st_blocks = s->st_blocks;
	st->st_atim = s->st_atim;
	st->st_mtim = s->st_mtim;
	st->st_ctim = s->st_ctim;
}
int __wrap_stat64(const char *path, struct stat64 *st)
{
	struct stat s;
	if (stat_path(path, &s) < 0)
		return -1;
	copy_stat64(st, &s);
	return 0;
}
int __wrap_lstat64(const char *path, struct stat64 *st)
{
	return __wrap_stat64(path, st);
}
int __wrap_fstat64(int fd, struct stat64 *st)
{
	struct stat s;
	if (fd_stat(fd, &s) < 0)
		return -1;
	copy_stat64(st, &s);
	return 0;
}
int __wrap_fstatat64(int dirfd, const char *path, struct stat64 *st, int flags)
{
	struct stat s;
	if (__wrap_fstatat(dirfd, path, &s, flags) < 0)
		return -1;
	copy_stat64(st, &s);
	return 0;
}
int __wrap___xstat64(int ver, const char *path, struct stat64 *st)
{
	(void)ver;
	return __wrap_stat64(path, st);
}
int __wrap___lxstat64(int ver, const char *path, struct stat64 *st)
{
	(void)ver;
	return __wrap_stat64(path, st);
}
int __wrap___fxstat64(int ver, int fd, struct stat64 *st)
{
	(void)ver;
	return __wrap_fstat64(fd, st);
}
#endif

int __wrap_mkdir(const char *path, mode_t mode)
{
	char p[1024];
	if (normalize_path(path, p, sizeof p) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	if (lookup_kind(p) != -1) {
		errno = EEXIST;
		return -1;
	}
	if (!parent_is_dir(p)) {
		errno = ENOENT;
		return -1;
	}
	if (make_dir_path(p, mode) < 0) {
		errno = ENOMEM;
		return -1;
	}
	return 0;
}

int __wrap_rmdir(const char *path)
{
	char p[1024];
	if (normalize_path(path, p, sizeof p) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	VfsNode *n = node_find(p);
	if (!n || !n->is_dir) {
		errno = ENOTDIR;
		return -1;
	}
	std::string pre = std::string(p) + "/";
	for (VfsNode *c = vfs_nodes; c; c = c->next) {
		if (strncmp(c->path, pre.c_str(), pre.size()) == 0) {
			errno = ENOTEMPTY;
			return -1;
		}
	}
	VfsNode **pp = &vfs_nodes;
	while (*pp) {
		if (*pp == n) {
			*pp = n->next;
			free(n->path);
			free(n->data);
			free(n);
			return 0;
		}
		pp = &(*pp)->next;
	}
	return 0;
}

int __wrap_unlink(const char *path)
{
	char p[1024];
	if (normalize_path(path, p, sizeof p) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	int kind = lookup_kind(p);
	if (kind == -1) {
		errno = ENOENT;
		return -1;
	}
	if (kind == 1 || kind == 3 || kind == 5) {
		errno = EISDIR;
		return -1;
	}
	if (is_readonly_path(p)) {
		errno = EROFS;
		return -1;
	}
	if (kind == 4) {
		VfsNode *n = node_overlay(p, 0);
		if (!n) {
			errno = ENOMEM;
			return -1;
		}
		n->whiteout = 1;
		n->mode = 0644;
		return 0;
	}
	if (kind != 0 && kind != 6) {
		errno = EROFS;
		return -1;
	}
	VfsNode **pp = &vfs_nodes;
	while (*pp) {
		if (strcmp((*pp)->path, p) == 0) {
			VfsNode *n = *pp;
			if (zip_has_file(p)) {
				/* The archive still holds this file: hide it. */
				free(n->data);
				n->data = nullptr;
				n->size = 0;
				n->cap = 0;
				n->is_dir = 0;
				n->special = 0;
				n->mode = 0644;
				n->whiteout = 1;
				return 0;
			}
			*pp = n->next;
			free(n->path);
			free(n->data);
			free(n);
			return 0;
		}
		pp = &(*pp)->next;
	}
	errno = ENOENT;
	return -1;
}

int __wrap_rename(const char *oldpath, const char *newpath)
{
	char a[1024], b[1024];
	if (normalize_path(oldpath, a, sizeof a) < 0 || normalize_path(newpath, b, sizeof b) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	if (is_readonly_path(a) || is_readonly_path(b)) {
		errno = EROFS;
		return -1;
	}
	if (strcmp(a, b) == 0)
		return 0;
	bool zip_source = lookup_kind(a) == 4;
	bool source_backed = zip_has_file(a);
	if (zip_source && materialize_game_file(a) < 0)
		return -1;
	VfsNode *n = node_find(a);
	if (!n) {
		errno = ENOENT;
		return -1;
	}
	if (!parent_is_dir(b)) {
		errno = ENOENT;
		return -1;
	}
	VfsNode *ex = node_find(b);
	if (ex && ex != n) {
		if (ex->is_dir || n->is_dir) {
			errno = EISDIR;
			return -1;
		}
		/* n replaces the old file (and any zip entry behind it) */
		VfsNode **pp = &vfs_nodes;
		while (*pp) {
			if (*pp == ex) {
				*pp = ex->next;
				free(ex->path);
				free(ex->data);
				free(ex);
				break;
			}
			pp = &(*pp)->next;
		}
	}
	free(n->path);
	n->path = (char *)malloc(strlen(b) + 1);
	if (!n->path) {
		errno = ENOMEM;
		return -1;
	}
	strcpy(n->path, b);
	n->path_len = strlen(b);
	if (source_backed) {
		VfsNode *w = node_overlay(a, 0);
		if (w) {
			w->whiteout = 1;
			w->mode = 0644;
		}
	}
	if (n->is_dir) {
		std::string pre = std::string(a) + "/";
		std::string npre = std::string(b) + "/";
		for (VfsNode *c = vfs_nodes; c; c = c->next) {
			if (strncmp(c->path, pre.c_str(), pre.size()) == 0) {
				std::string rest = c->path + pre.size();
				std::string np = npre + rest;
				char *p = (char *)malloc(np.size() + 1);
				if (p) {
					free(c->path);
					c->path = p;
					strcpy(c->path, np.c_str());
					c->path_len = np.size();
				}
			}
		}
	}
	return 0;
}

int __wrap_access(const char *path, int mode)
{
	char p[1024];
	if (normalize_path(path, p, sizeof p) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	if (lookup_kind(p) == -1) {
		errno = ENOENT;
		return -1;
	}
	if ((mode & W_OK) && is_readonly_path(p)) {
		errno = EROFS;
		return -1;
	}
	return 0;
}

int __wrap_faccessat(int dirfd, const char *path, int mode, int flags)
{
	(void)flags;
	if (dirfd == AT_FDCWD)
		return __wrap_access(path, mode);
	if (dirfd < 3 || dirfd >= 256 || !vfs_fds[dirfd].used || vfs_fds[dirfd].kind != 1) {
		errno = EBADF;
		return -1;
	}
	char full[2048];
	snprintf(full, sizeof full, "%s/%s", vfs_fds[dirfd].dir_path, path);
	return __wrap_access(full, mode);
}

int __wrap_chmod(const char *path, mode_t mode)
{
	char p[1024];
	if (normalize_path(path, p, sizeof p) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	VfsNode *n = node_find(p);
	if (!n) {
		errno = ENOENT;
		return -1;
	}
	n->mode = mode;
	return 0;
}

int __wrap_truncate(const char *path, off_t length)
{
	char p[1024];
	if (normalize_path(path, p, sizeof p) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	if (is_readonly_path(p)) {
		errno = EROFS;
		return -1;
	}
	if (lookup_kind(p) == 4 && materialize_game_file(p) < 0)
		return -1;
	VfsNode *n = node_find(p);
	if (!n || n->is_dir) {
		errno = n ? EISDIR : ENOENT;
		return -1;
	}
	if (length < 0) {
		errno = EINVAL;
		return -1;
	}
	if (node_resize(n, (size_t)length) < 0) {
		errno = ENOMEM;
		return -1;
	}
	return 0;
}

int __wrap_ftruncate(int fd, off_t length)
{
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	VfsFd *f = &vfs_fds[fd];
	if (!f->node || f->node->is_dir) {
		errno = EINVAL;
		return -1;
	}
	if (length < 0) {
		errno = EINVAL;
		return -1;
	}
	if (node_resize(f->node, (size_t)length) < 0) {
		errno = ENOMEM;
		return -1;
	}
	return 0;
}

#ifdef __GLIBC__
int __wrap_truncate64(const char *path, off64_t length)
{
	return __wrap_truncate(path, (off_t)length);
}
int __wrap_ftruncate64(int fd, off64_t length)
{
	return __wrap_ftruncate(fd, (off_t)length);
}
#endif

int __wrap_chdir(const char *path)
{
	char p[1024];
	if (normalize_path(path, p, sizeof p) < 0) {
		errno = ENAMETOOLONG;
		return -1;
	}
	int k = lookup_kind(p);
	if (k != 1 && k != 3 && k != 5) {
		errno = k == -1 ? ENOENT : ENOTDIR;
		return -1;
	}
	strncpy(vfs_cwd, p, sizeof vfs_cwd - 1);
	vfs_cwd[sizeof vfs_cwd - 1] = 0;
	return 0;
}

char *__wrap_getcwd(char *buf, size_t size)
{
	size_t len = strlen(vfs_cwd);
	if (!buf) {
		if (size == 0)
			size = len + 1;
		buf = (char *)malloc(size);
		if (!buf) {
			errno = ENOMEM;
			return nullptr;
		}
	}
	if (size <= len) {
		errno = ERANGE;
		return nullptr;
	}
	memcpy(buf, vfs_cwd, len + 1);
	return buf;
}

ssize_t __wrap_readlink(const char *path, char *buf, size_t bufsiz)
{
	(void)path; (void)buf; (void)bufsiz;
	errno = EINVAL;
	return -1;
}

int __wrap_symlink(const char *target, const char *linkpath)
{
	(void)target; (void)linkpath;
	errno = EPERM;
	return -1;
}

int __wrap_link(const char *oldpath, const char *newpath)
{
	(void)oldpath; (void)newpath;
	errno = EPERM;
	return -1;
}

int __wrap_dup(int fd)
{
	if (fd >= 0 && fd <= 2)
		return __real_dup(fd);
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	int nfd = fd_alloc();
	if (nfd < 0) {
		errno = EMFILE;
		return -1;
	}
	VfsFd copy = vfs_fds[fd];
	copy.dir_names = nullptr;
	vfs_fds[nfd] = copy;
	return nfd;
}

int __wrap_dup2(int oldfd, int newfd)
{
	if (newfd >= 0 && newfd <= 2)
		return __real_dup2(oldfd, newfd);
	if (oldfd < 3 || oldfd >= 256 || !vfs_fds[oldfd].used || newfd < 3 || newfd >= 256) {
		errno = EBADF;
		return -1;
	}
	if (vfs_fds[newfd].used)
		fd_close_internal(newfd);
	VfsFd copy = vfs_fds[oldfd];
	copy.dir_names = nullptr;
	vfs_fds[newfd] = copy;
	return newfd;
}

int __wrap_fcntl(int fd, int cmd, ...)
{
	va_list ap;
	va_start(ap, cmd);
	unsigned long arg = va_arg(ap, unsigned long);
	va_end(ap);
	if (fd >= 0 && fd <= 2) {
		if (cmd == F_GETFD || cmd == F_GETFL)
			return 0;
		if (cmd == F_SETFD || cmd == F_SETFL)
			return 0;
		return __real_fcntl(fd, cmd, arg);
	}
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used) {
		errno = EBADF;
		return -1;
	}
	switch (cmd) {
	case F_DUPFD:
	case F_DUPFD_CLOEXEC: {
		int nfd = fd_alloc();
		if (nfd < 0) {
			errno = EMFILE;
			return -1;
		}
		vfs_fds[nfd] = vfs_fds[fd];
		vfs_fds[nfd].dir_names = nullptr;
		return nfd;
	}
	case F_GETFD:
		return 0;
	case F_SETFD:
		return 0;
	case F_GETFL:
		return vfs_fds[fd].flags;
	case F_SETFL:
		return 0;
	case F_GETLK:
	case F_SETLK:
	case F_SETLKW:
		return 0;
	default:
		errno = EINVAL;
		return -1;
	}
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
	(void)fd; (void)request;
	return 0;
}

int __wrap_isatty(int fd)
{
	(void)fd;
	return 0;
}

DIR *__wrap_opendir(const char *path)
{
	char p[1024];
	if (normalize_path(path, p, sizeof p) < 0) {
		errno = ENAMETOOLONG;
		return nullptr;
	}
	int k = lookup_kind(p);
	if (k == -1) {
		errno = ENOENT;
		return nullptr;
	}
	if (k != 1 && k != 3 && k != 5) {
		errno = ENOTDIR;
		return nullptr;
	}
	int fd = __wrap_open(p, O_RDONLY | O_DIRECTORY);
	if (fd < 0)
		return nullptr;
	DIR *d = (DIR *)calloc(1, sizeof(void *));
	/* our DIR object is a small struct cast to DIR*; we allocate it below */
	VfsFd *f = &vfs_fds[fd];
	f->dir_names = new std::vector<std::string>();
	list_dir(p, *f->dir_names);
	f->dir_index = 0;
	f->kind = 1;
	(void)d;
	free(d);
	return (DIR *)f;
}

DIR *__wrap_fdopendir(int fd)
{
	if (fd < 3 || fd >= 256 || !vfs_fds[fd].used || vfs_fds[fd].kind != 1) {
		errno = EBADF;
		return nullptr;
	}
	VfsFd *f = &vfs_fds[fd];
	if (!f->dir_names) {
		f->dir_names = new std::vector<std::string>();
		list_dir(f->dir_path, *f->dir_names);
		f->dir_index = 0;
	}
	return (DIR *)f;
}

struct dirent *__wrap_readdir(DIR *dirp)
{
	/* DIR* is our VfsFd pointer */
	if (!dirp)
		return nullptr;
	VfsFd *f = (VfsFd *)dirp;
	if (!f->used || !f->dir_names)
		return nullptr;
	if (f->dir_index >= f->dir_names->size())
		return nullptr;
	static struct dirent de;
	memset(&de, 0, sizeof de);
	const std::string &name = (*f->dir_names)[f->dir_index++];
	strncpy(de.d_name, name.c_str(), sizeof de.d_name - 1);
	de.d_name[sizeof de.d_name - 1] = 0;
	char child[2048];
	if (strcmp(f->dir_path, "/") == 0)
		snprintf(child, sizeof child, "/%s", de.d_name);
	else
		snprintf(child, sizeof child, "%s/%s", f->dir_path, de.d_name);
	int k = lookup_kind(child);
	de.d_type = (k == 1 || k == 3 || k == 5) ? DT_DIR : DT_REG;
	de.d_ino = (ino_t)(de.d_name[0] + (unsigned char)de.d_name[1] * 256);
	de.d_reclen = sizeof de;
	return &de;
}

#ifdef __GLIBC__
struct dirent64 *__wrap_readdir64(DIR *dirp)
{
	return (struct dirent64 *)__wrap_readdir(dirp);
}
#endif

int __wrap_closedir(DIR *dirp)
{
	if (!dirp)
		return -1;
	VfsFd *f = (VfsFd *)dirp;
	if (!f->used)
		return -1;
	/* find which fd this is */
	for (int i = 3; i < 256; i++) {
		if (&vfs_fds[i] == f) {
			fd_close_internal(i);
			return 0;
		}
	}
	return 0;
}

int __wrap_dirfd(DIR *dirp)
{
	if (!dirp)
		return -1;
	VfsFd *f = (VfsFd *)dirp;
	for (int i = 3; i < 256; i++)
		if (&vfs_fds[i] == f)
			return i;
	return -1;
}

void __wrap_rewinddir(DIR *dirp)
{
	if (!dirp)
		return;
	VfsFd *f = (VfsFd *)dirp;
	f->dir_index = 0;
}

long __wrap_telldir(DIR *dirp)
{
	if (!dirp)
		return 0;
	VfsFd *f = (VfsFd *)dirp;
	return (long)f->dir_index;
}

void __wrap_seekdir(DIR *dirp, long loc)
{
	if (!dirp)
		return;
	VfsFd *f = (VfsFd *)dirp;
	if (loc >= 0 && (size_t)loc <= f->dir_names->size())
		f->dir_index = (size_t)loc;
}

char *__wrap_realpath(const char *path, char *resolved)
{
	char p[1024];
	if (normalize_path(path, p, sizeof p) < 0)
		return nullptr;
	if (lookup_kind(p) == -1) {
		errno = ENOENT;
		return nullptr;
	}
	if (resolved) {
		strncpy(resolved, p, PATH_MAX - 1);
		resolved[PATH_MAX - 1] = 0;
		return resolved;
	}
	char *rv = (char *)malloc(strlen(p) + 1);
	if (rv)
		strcpy(rv, p);
	return rv;
}

mode_t __wrap_umask(mode_t mask)
{
	(void)mask;
	return 022;
}

uid_t __wrap_getuid(void) { return 1000; }
uid_t __wrap_geteuid(void) { return 1000; }
gid_t __wrap_getgid(void) { return 1000; }
gid_t __wrap_getegid(void) { return 1000; }
pid_t __wrap_getpid(void) { return 1; }
pid_t __wrap_getppid(void) { return 0; }

int __wrap_uname(struct utsname *u)
{
	memset(u, 0, sizeof *u);
	strcpy(u->sysname, "Linux");
	strcpy(u->nodename, "chimera");
	strcpy(u->release, "5.15.0");
	strcpy(u->version, "#1 chimera");
	strcpy(u->machine, "x86_64");
#ifdef _GNU_SOURCE
	strcpy(u->domainname, "(none)");
#endif
	return 0;
}

long __wrap_sysconf(int name)
{
	switch (name) {
#ifdef _SC_PAGESIZE
	case _SC_PAGESIZE: return 4096;
#endif
#ifdef _SC_NPROCESSORS_ONLN
	case _SC_NPROCESSORS_ONLN: return 1;
#endif
#ifdef _SC_NPROCESSORS_CONF
	case _SC_NPROCESSORS_CONF: return 1;
#endif
#ifdef _SC_OPEN_MAX
	case _SC_OPEN_MAX: return 256;
#endif
#ifdef _SC_CLK_TCK
	case _SC_CLK_TCK: return 100;
#endif
#ifdef _SC_PHYS_PAGES
	case _SC_PHYS_PAGES: return 262144;
#endif
#ifdef _SC_AVPHYS_PAGES
	case _SC_AVPHYS_PAGES: return 131072;
#endif
#ifdef _SC_ARG_MAX
	case _SC_ARG_MAX: return 131072;
#endif
	default:
		return 256;
	}
}

ssize_t __wrap_getrandom(void *buf, size_t len, unsigned int flags)
{
	(void)flags;
	chimera_random_bytes((uint8_t *)buf, len);
	return (ssize_t)len;
}

int __wrap_getentropy(void *buf, size_t len)
{
	if (len > 256)
		return -1;
	chimera_random_bytes((uint8_t *)buf, len);
	return 0;
}

int __wrap_clock_gettime(clockid_t clk, struct timespec *ts)
{
	int64_t sec;
	int32_t nsec;
	if (clk == CLOCK_REALTIME || clk == CLOCK_REALTIME_COARSE) {
		chimera_now_timespec(&sec, &nsec);
	} else {
		chimera_mono_timespec(&sec, &nsec);
	}
	ts->tv_sec = (time_t)sec;
	ts->tv_nsec = nsec;
	return 0;
}

int __wrap_clock_getres(clockid_t clk, struct timespec *ts)
{
	(void)clk;
	if (ts) {
		ts->tv_sec = 0;
		ts->tv_nsec = 1;
	}
	return 0;
}

int __wrap_gettimeofday(struct timeval *tv, void *tz)
{
	(void)tz;
	if (tv) {
		uint64_t fps = g_state.fps ? g_state.fps : 60;
		__uint128_t us = (__uint128_t)(uint64_t)g_state.start_time * 1000000ull +
			(__uint128_t)g_state.frame_count * 1000000ull / fps;
		tv->tv_sec = (time_t)(us / 1000000ull);
		tv->tv_usec = (suseconds_t)(us % 1000000ull);
	}
	return 0;
}

time_t __wrap_time(time_t *t)
{
	int64_t sec;
	int32_t nsec;
	chimera_now_timespec(&sec, &nsec);
	if (t)
		*t = (time_t)sec;
	return (time_t)sec;
}

clock_t __wrap_times(struct tms *buf)
{
	if (buf)
		memset(buf, 0, sizeof *buf);
	return (clock_t)g_state.frame_count;
}

int __wrap_nanosleep(const struct timespec *req, struct timespec *rem)
{
	(void)req;
	if (rem) {
		rem->tv_sec = 0;
		rem->tv_nsec = 0;
	}
	return 0;
}

int __wrap_clock_nanosleep(clockid_t clk, int flags, const struct timespec *req, struct timespec *rem)
{
	(void)clk; (void)flags; (void)req;
	if (rem) {
		rem->tv_sec = 0;
		rem->tv_nsec = 0;
	}
	return 0;
}

int __wrap_usleep(useconds_t usec)
{
	(void)usec;
	return 0;
}

unsigned int __wrap_sleep(unsigned int seconds)
{
	(void)seconds;
	return 0;
}

int __wrap_select(int nfds, fd_set *rfds, fd_set *wfds, fd_set *efds, struct timeval *timeout)
{
	(void)nfds; (void)rfds; (void)wfds; (void)efds; (void)timeout;
	errno = ENOSYS;
	return -1;
}

int __wrap_epoll_create1(int flags)
{
	/* miniBox has no epoll; letting selectors fall back to poll keeps the
	 * native and guest Python paths identical. */
	(void)flags;
	errno = ENOSYS;
	return -1;
}

int __wrap_epoll_ctl(int epfd, int op, int fd, struct epoll_event *event)
{
	(void)op; (void)fd; (void)event;
	if (epfd < 3 || epfd >= 256 || !vfs_fds[epfd].used) {
		errno = EBADF;
		return -1;
	}
	errno = ENOSYS;
	return -1;
}

int __wrap_epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout)
{
	(void)events; (void)maxevents; (void)timeout;
	if (epfd < 3 || epfd >= 256 || !vfs_fds[epfd].used) {
		errno = EBADF;
		return -1;
	}
	errno = ENOSYS;
	return -1;
}

int __wrap_inotify_init1(int flags)
{
	(void)flags;
	errno = ENOSYS;
	return -1;
}

int __wrap_inotify_init(void)
{
	errno = ENOSYS;
	return -1;
}

int __wrap_inotify_add_watch(int fd, const char *pathname, uint32_t mask)
{
	(void)fd; (void)pathname; (void)mask;
	errno = ENOSYS;
	return -1;
}

int __wrap_inotify_rm_watch(int fd, int wd)
{
	(void)fd; (void)wd;
	errno = ENOSYS;
	return -1;
}

int __wrap_poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
	(void)timeout;
	int ready = 0;
	for (nfds_t i = 0; i < nfds; i++) {
		int fd = fds[i].fd;
		short rev = 0;
		if (fd < 0) {
			rev = 0;
		} else if (fd <= 2 || (fd < 256 && vfs_fds[fd].used)) {
			short want = fds[i].events;
			if (want & (POLLIN | POLLRDNORM))
				rev |= POLLIN;
			if (want & (POLLOUT | POLLWRNORM))
				rev |= POLLOUT;
			if (rev)
				ready++;
		} else {
			rev = POLLNVAL;
			ready++;
		}
		fds[i].revents = rev;
	}
	return ready;
}

FILE *__wrap_fopen(const char *path, const char *mode)
{
	int flags = 0;
	if (strchr(mode, '+'))
		flags = O_RDWR;
	else if (strchr(mode, 'w'))
		flags = O_WRONLY;
	else if (strchr(mode, 'a'))
		flags = O_WRONLY;
	else
		flags = O_RDONLY;
	if (strchr(mode, 'w'))
		flags |= O_CREAT | O_TRUNC;
	if (strchr(mode, 'a'))
		flags |= O_CREAT | O_APPEND;
	int fd = vfs_open_path(path, flags, 0644);
	if (fd < 0)
		return nullptr;
	int *cookie = (int *)malloc(sizeof(int));
	if (!cookie) {
		fd_close_internal(fd);
		errno = ENOMEM;
		return nullptr;
	}
	*cookie = fd;
	cookie_io_functions_t io;
	memset(&io, 0, sizeof io);
	io.read = [](void *c, char *buf, size_t n) -> ssize_t {
		int fd2 = *(int *)c;
		ssize_t r = fd_read(fd2, buf, n);
		return r;
	};
	io.write = [](void *c, const char *buf, size_t n) -> ssize_t {
		int fd2 = *(int *)c;
		return fd_write(fd2, buf, n);
	};
	io.seek = [](void *c, off64_t *off, int whence) -> int {
		int fd2 = *(int *)c;
		off_t r = __wrap_lseek(fd2, (off_t)*off, whence);
		if (r < 0)
			return -1;
		*off = (off64_t)r;
		return 0;
	};
	io.close = [](void *c) -> int {
		int fd2 = *(int *)c;
		if (fd2 >= 3)
			fd_close_internal(fd2);
		free(c);
		return 0;
	};
	FILE *fp = fopencookie(cookie, mode, io);
	if (!fp) {
		fd_close_internal(fd);
		free(cookie);
		return nullptr;
	}
	return fp;
}

#ifdef __GLIBC__
FILE *__wrap_fopen64(const char *path, const char *mode)
{
	return __wrap_fopen(path, mode);
}
#endif

} /* extern "C" */
