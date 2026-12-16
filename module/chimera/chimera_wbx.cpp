/* chimera_wbx.cpp - the project's settings and files, read from the mounted
 * control files "settings", "slots" and "rom.name" through the host's VFS,
 * without going through the core's own virtual disk wrappers. */
#include "chimera_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define JSMN_STATIC
#include <jsmn.h>

extern "C" int __real_open(const char *, int, ...);
extern "C" ssize_t __real_read(int, void *, size_t);
extern "C" int __real_close(int);

int chimera_host_read_file(const char *name, uint8_t **out, size_t *out_size)
{
	*out = nullptr;
	*out_size = 0;
	int fd = __real_open(name, O_RDONLY);
	if (fd < 0)
		return 0;
	size_t cap = 4096, len = 0;
	uint8_t *buf = (uint8_t *)malloc(cap);
	if (!buf) {
		__real_close(fd);
		return 0;
	}
	for (;;) {
		if (len == cap) {
			cap *= 2;
			uint8_t *nb = (uint8_t *)realloc(buf, cap);
			if (!nb) {
				free(buf);
				__real_close(fd);
				return 0;
			}
			buf = nb;
		}
		ssize_t n = __real_read(fd, buf + len, cap - len);
		if (n <= 0)
			break;
		len += (size_t)n;
	}
	__real_close(fd);
	*out = buf;
	*out_size = len;
	return 1;
}

static int read_control(const char *name, char *buf, int bufsz)
{
	uint8_t *data = nullptr;
	size_t size = 0;
	if (!chimera_host_read_file(name, &data, &size))
		return 0;
	if ((int)size >= bufsz)
		size = (size_t)bufsz - 1;
	memcpy(buf, data, size);
	buf[size] = 0;
	free(data);
	return 1;
}

int chimera_setting_str(const char *key, char *out, int outsz)
{
	char buf[8192];
	if (!read_control("settings", buf, sizeof buf))
		return 0;
	jsmn_parser p;
	jsmntok_t tok[256];
	jsmn_init(&p);
	int r = jsmn_parse(&p, buf, strlen(buf), tok, (int)(sizeof tok / sizeof tok[0]));
	if (r < 1 || tok[0].type != JSMN_OBJECT)
		return 0;
	size_t klen = strlen(key);
	for (int i = 1; i + 1 < r; i += 2) {
		if (tok[i + 1].type == JSMN_OBJECT || tok[i + 1].type == JSMN_ARRAY)
			return 0;
		jsmntok_t *k = &tok[i];
		if (k->type == JSMN_STRING && (size_t)(k->end - k->start) == klen &&
				strncmp(buf + k->start, key, klen) == 0) {
			jsmntok_t *v = &tok[i + 1];
			int vlen = v->end - v->start;
			if (vlen >= outsz)
				vlen = outsz - 1;
			memcpy(out, buf + v->start, (size_t)vlen);
			out[vlen] = 0;
			return 1;
		}
	}
	return 0;
}

long chimera_setting_long(const char *key, long dflt)
{
	char v[64];
	if (!chimera_setting_str(key, v, sizeof v))
		return dflt;
	return strtol(v, nullptr, 0);
}

int chimera_slot_count(const char *id)
{
	char buf[8192];
	if (!read_control("slots", buf, sizeof buf))
		return 0;
	jsmn_parser p;
	jsmntok_t tok[512];
	jsmn_init(&p);
	int r = jsmn_parse(&p, buf, strlen(buf), tok, (int)(sizeof tok / sizeof tok[0]));
	if (r < 1 || tok[0].type != JSMN_OBJECT)
		return 0;
	int i = 1;
	for (int pair = 0; pair < tok[0].size && i < r; pair++) {
		int klen = tok[i].end - tok[i].start;
		int match = tok[i].type == JSMN_STRING && (int)strlen(id) == klen &&
			memcmp(buf + tok[i].start, id, (size_t)klen) == 0;
		i++;
		if (i >= r)
			break;
		if (tok[i].type != JSMN_ARRAY) {
			i++;
			continue;
		}
		int count = tok[i].size;
		i++;
		if (match)
			return count;
		i += count;
	}
	return 0;
}

const char *chimera_slot_name(const char *id, int index, char *out, int outsz)
{
	char buf[8192];
	if (!read_control("slots", buf, sizeof buf))
		return nullptr;
	jsmn_parser p;
	jsmntok_t tok[512];
	jsmn_init(&p);
	int r = jsmn_parse(&p, buf, strlen(buf), tok, (int)(sizeof tok / sizeof tok[0]));
	if (r < 1 || tok[0].type != JSMN_OBJECT)
		return nullptr;
	int i = 1;
	for (int pair = 0; pair < tok[0].size && i < r; pair++) {
		int klen = tok[i].end - tok[i].start;
		int match = tok[i].type == JSMN_STRING && (int)strlen(id) == klen &&
			memcmp(buf + tok[i].start, id, (size_t)klen) == 0;
		i++;
		if (i >= r)
			break;
		if (tok[i].type != JSMN_ARRAY) {
			i++;
			continue;
		}
		int count = tok[i].size;
		i++;
		if (match) {
			if (index < 0 || index >= count)
				return nullptr;
			jsmntok_t *t = &tok[i + index];
			if (t->type != JSMN_STRING)
				return nullptr;
			int len = t->end - t->start;
			if (len >= outsz)
				len = outsz - 1;
			memcpy(out, buf + t->start, (size_t)len);
			out[len] = 0;
			return out;
		}
		i += count;
	}
	return nullptr;
}
