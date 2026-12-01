/* Worker-side executable cache and LRU (owner: M2)
 *
 * A program the scheduler sends in full is also kept in the cache folder
 * ($OSN_CACHE_DIR, default ./cache) as <file name>_<hash>. The scheduler
 * computes the hash; the worker only uses it as part of the file name.
 * A cached file's mtime is its "last used" time for LRU eviction. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "worker.h"

#define DEFAULT_CACHE_MB 512
#define CPATH (2 * MAX_PATH_LEN + HASH_LEN + 16)   /* room for <dir>/<name>_<hash> */

#ifdef __APPLE__
#define MTIME(st) ((st).st_mtimespec)
#else
#define MTIME(st) ((st).st_mtim)
#endif

static char      cache_dir[MAX_PATH_LEN] = "cache";
static long long cache_limit = (long long)DEFAULT_CACHE_MB * 1024 * 1024;

void cache_init(void)
{
    const char *d = getenv("OSN_CACHE_DIR");
    if (d && *d) snprintf(cache_dir, sizeof cache_dir, "%s", d);

    const char *mb = getenv("OSN_CACHE_SIZE_MB");
    if (mb && *mb) {
        char *end;
        long v = strtol(mb, &end, 10);
        if (*end == '\0' && v > 0) cache_limit = (long long)v * 1024 * 1024;
        else wlog("Ignoring bad OSN_CACHE_SIZE_MB '%s', using %d MB", mb, DEFAULT_CACHE_MB);
    }
    if (mkdir(cache_dir, 0755) < 0 && errno != EEXIST)
        wlog("Cannot create cache folder %s: %s", cache_dir, strerror(errno));
    wlog("Executable cache: %s (limit %lld MB)", cache_dir, cache_limit / (1024 * 1024));
}

/* The hash becomes part of a file name, so accept hex digits only. */
int cache_hash_ok(const char *hash)
{
    size_t n = strlen(hash);
    if (n == 0 || n >= HASH_LEN) return 0;
    for (size_t i = 0; i < n; i++)
        if (!isxdigit((unsigned char)hash[i])) return 0;
    return 1;
}

/* The hash part of a cache file name (after the last '_'), or NULL. */
static const char *hash_of(const char *fname)
{
    const char *u = strrchr(fname, '_');
    return (u && fname[0] != '.' && cache_hash_ok(u + 1)) ? u + 1 : NULL;
}

/* Path of the cached file for `hash`. 0 found, -1 not cached. */
static int find_entry(const char *hash, char *out, size_t n)
{
    DIR *d = opendir(cache_dir);
    if (!d) return -1;
    int found = -1;
    struct dirent *e;
    while (found < 0 && (e = readdir(d))) {
        const char *h = hash_of(e->d_name);
        if (h && strcmp(h, hash) == 0) {
            snprintf(out, n, "%s/%s", cache_dir, e->d_name);
            found = 0;
        }
    }
    closedir(d);
    return found;
}

static int copy_file(const char *src, const char *dst)
{
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (out < 0) { close(in); return -1; }

    char buf[65536];
    int bad = 0;
    for (;;) {
        ssize_t r = read(in, buf, sizeof buf);
        if (r == 0) break;
        if (r < 0) { if (errno == EINTR) continue; bad = 1; break; }
        for (ssize_t off = 0; off < r && !bad; ) {
            ssize_t w = write(out, buf + off, (size_t)(r - off));
            if (w < 0) { if (errno != EINTR) bad = 1; }
            else off += w;
        }
        if (bad) break;
    }
    close(in);
    if (close(out) < 0) bad = 1;
    if (!bad) chmod(dst, 0755);
    return bad ? -1 : 0;
}

/* Keep a copy of a program the scheduler sent in full. Written to a temporary
 * name and renamed, so a half-written file is never taken for a cached one.
 * 0 ok, -1 failed (the job still runs; the program is just not cached). */
int cache_store(const char *src, const char *name, const char *hash)
{
    char old[CPATH], tmp[CPATH], dst[CPATH];
    if (find_entry(hash, old, sizeof old) == 0) unlink(old);   /* same program, other name */
    snprintf(tmp, sizeof tmp, "%s/.tmp_%s", cache_dir, hash);
    snprintf(dst, sizeof dst, "%s/%s_%s", cache_dir, name, hash);
    if (copy_file(src, tmp) < 0 || rename(tmp, dst) < 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}
/* Copy the cached program for `hash` to `dst` (the job's directory) and mark
 * it as just used for LRU. 0 ok, -1 not cached (or the copy failed). */
int cache_fetch(const char *hash, const char *dst)
{
    char src[CPATH];
    if (find_entry(hash, src, sizeof src) < 0 || copy_file(src, dst) < 0) return -1;
    utimensat(AT_FDCWD, src, NULL, 0);         /* mtime = now: "used when a job starts from it" */
    return 0;
}
static int older(struct timespec a, struct timespec b)
{
    return a.tv_sec < b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec < b.tv_nsec);
}

/* Delete least recently used programs until the folder fits the limit again.
 * Never deletes `keep` (the program just stored) or one a running job uses.
 * Returns how many programs were deleted. */
int cache_evict(const char *keep, int (*in_use)(const char *hash))
{
    int evicted = 0;
    for (;;) {
        DIR *d = opendir(cache_dir);
        if (!d) return evicted;
        long long total = 0;
        char victim[CPATH] = "";
        struct timespec oldest = {0, 0};
        struct dirent *e;
        while ((e = readdir(d))) {
            const char *h = hash_of(e->d_name);
            if (!h) continue;
            char path[CPATH];
            struct stat st;
            snprintf(path, sizeof path, "%s/%s", cache_dir, e->d_name);
            if (stat(path, &st) < 0 || !S_ISREG(st.st_mode)) continue;
            total += st.st_size;
            if ((keep && strcmp(h, keep) == 0) || in_use(h)) continue;   /* protected */
            if (!victim[0] || older(MTIME(st), oldest)) {
                snprintf(victim, sizeof victim, "%s", path);
                oldest = MTIME(st);
            }
        }
        closedir(d);

        if (total <= cache_limit) return evicted;
        if (!victim[0]) {
            wlog("Cache is over its limit, but every program in it is in use");
            return evicted;
        }
        if (unlink(victim) < 0) return evicted;
        wlog("Cache over limit (%.2f MB > %lld MB): evicted %s",
             total / (1024.0 * 1024.0), cache_limit / (1024 * 1024), strrchr(victim, '/') + 1);
        evicted++;
    }
}
/* Hashes of every cached program, at most `max`. Returns the count. */
int cache_list(char (*hashes)[HASH_LEN], int max)
{
    DIR *d = opendir(cache_dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while (n < max && (e = readdir(d))) {
        const char *h = hash_of(e->d_name);
        if (!h) continue;
        memset(hashes[n], 0, HASH_LEN);
        snprintf(hashes[n], HASH_LEN, "%s", h);
        n++;
    }
    closedir(d);
    return n;
}