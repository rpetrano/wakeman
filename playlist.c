#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <magic.h>

#include "playlist.h"
#include "log.h"

struct wakeman_dir_cache_entry {
	char *name;   // basename only
	bool  valid;
};

struct wakeman_dir_cache {
	struct wakeman_dir_cache_entry  *entries;
	size_t  count;
	size_t  capacity;
	FILE   *fp;   // append handle, may be NULL
};

static void dir_cache_init(struct wakeman_dir_cache *db) {
	db->entries   = NULL;
	db->count     = 0;
	db->capacity  = 0;
	db->fp        = NULL;
}

static void dir_cache_free(struct wakeman_dir_cache *db) {
	if (!db) return;

	if (db->fp) {
		fclose(db->fp);
		db->fp = NULL;
	}
	for (size_t i = 0; i < db->count; ++i) {
		free(db->entries[i].name);
	}
	free(db->entries);
	db->entries    = NULL;
	db->count      = 0;
	db->capacity   = 0;
}

static bool dir_cache_add_mem(struct wakeman_dir_cache *db,
		const char *name, bool valid) {
	if (!db) return false;

	if (db->count >= db->capacity) {
		size_t new_cap = db->capacity ? db->capacity * 2 : 16;
		struct wakeman_dir_cache_entry *new_arr =
			realloc(db->entries, new_cap * sizeof(*new_arr));
		if (!new_arr) {
			wakeman_log(LOG_ERROR, "dir_cache: OOM realloc");
			return false;
		}
		db->entries    = new_arr;
		db->capacity   = new_cap;
	}

	db->entries[db->count].name = strdup(name);
	db->entries[db->count].valid = valid;
	if (!db->entries[db->count].name) {
		wakeman_log(LOG_ERROR, "dir_cache: OOM strdup");
		return false;
	}
	db->count++;
	return true;
}

static bool dir_cache_lookup(const struct wakeman_dir_cache *db,
		const char *name, bool *out_valid) {
	if (!db) return false;
	for (size_t i = 0; i < db->count; ++i) {
		if (strcmp(db->entries[i].name, name) == 0) {
			if (out_valid) {
				*out_valid = db->entries[i].valid;
			}
			return true;
		}
	}
	return false;
}

// dirpath + "/.wakeman-dircache"
static void dir_cache_load(struct wakeman_dir_cache *db,
		const char *dirpath) {
	char path[PATH_MAX];

	int n = snprintf(path, sizeof(path), "%s/.wakeman-dircache", dirpath);
	if (n <= 0 || n >= (int)sizeof(path)) {
		wakeman_log(LOG_ERROR, "dir_cache: path too long for %s", dirpath);
		return;
	}

	// Load existing list (if any)
	FILE *f = fopen(path, "r");
	if (f) {
		char line[PATH_MAX + 4];
		while (fgets(line, sizeof(line), f)) {
			// strip newline(s)
			line[strcspn(line, "\r\n")] = '\0';
			if (line[0] == '\0') {
				continue;
			}

			char flag = line[0];
			if (( flag != '0' && flag != '1') || line[1] != ' ') {
				wakeman_log(LOG_INFO, "dir_cache: nonfatal corrupt db at %s, entry %s", dirpath, line);
				continue;
			}

			bool valid = (flag == '1');
			const char *name = line + 2;
			if (name[0] == '\0') {
				wakeman_log(LOG_INFO, "dir_cache: empty filename in db at %s, skipping", dirpath);
				continue;
			}

			dir_cache_add_mem(db, name, valid);
		}
		fclose(f);
	}

	// Open for append (create if missing)
	db->fp = fopen(path, "a");
	if (!db->fp) {
		wakeman_log_errno(LOG_ERROR, "dir_cache: fopen(%s, 'a') failed", path);
		// Not fatal; we'll just not persist new entries this run
	}
}

// add and persist
static void dir_cache_add(struct wakeman_dir_cache *db,
		const char *name, bool valid) {
	if (!db || !name || name[0] == '\0') {
		return;
	}

	if (dir_cache_lookup(db, name, NULL)) {
		return;
	}

	if (!dir_cache_add_mem(db, name, valid)) {
		return;
	}

	if (db->fp) {
		fprintf(db->fp, "%c %s\n", valid ? '1' : '0', name);
		fflush(db->fp);
	}
}

static bool wakeman_is_media_mime(const char *path) {
	static magic_t magic_cookie = NULL;

	if (!magic_cookie) {
		magic_cookie = magic_open(MAGIC_MIME_TYPE);
		if (!magic_cookie) {
			wakeman_log(LOG_ERROR, "libmagic: magic_open() failed, falling back to skipping");
			return false;
		}
		if (magic_load(magic_cookie, NULL) != 0) {
			wakeman_log(LOG_ERROR, "libmagic: magic_load() failed: %s",
					magic_error(magic_cookie));
			magic_close(magic_cookie);
			magic_cookie = NULL;
			return false;
		}
	}

	const char *mime = magic_file(magic_cookie, path);
	if (!mime) {
		wakeman_log(LOG_DEBUG, "libmagic: magic_file(%s) failed: %s",
				path, magic_error(magic_cookie));
		return false;
	}

	if (strncmp(mime, "image/", 6) == 0) {
		return true;
	}
	if (strncmp(mime, "video/", 6) == 0) {
		return true;
	}

	wakeman_log(LOG_INFO, "Skipping non-media file %s (mime=%s)", path, mime);
	return false;
}

void wakeman_clear_playlist(struct wakeman_state *state) {
	struct wakeman_playlist_item *item, *tmp;
	wl_list_for_each_safe(item, tmp, &state->playlist, link) {
		wl_list_remove(&item->link);
		free(item->path);
		free(item->url_path);
		free(item);
	}
	state->current = NULL;
}

static bool playlist_append(struct wl_list *playlist, const char *path) {
	struct wakeman_playlist_item *item =
		calloc(1, sizeof(*item));
	if (!item) {
		wakeman_log(LOG_ERROR, "Out of memory");
		return false;
	}

	item->path = strdup(path);

	char url_path[PATH_MAX];
	int n = snprintf(url_path, sizeof(url_path), "%s.url", path);
	if (n > 0 && n < (int)sizeof(url_path) &&
		access(url_path, R_OK) == 0) {
		item->url_path = strdup(url_path);
	}

	wl_list_insert(playlist, &item->link);
	return true;
}

void wakeman_scan_dir(struct wakeman_state *state, const char *dirpath) {
	DIR *d = opendir(dirpath);
	if (!d) {
		wakeman_log_errno(LOG_ERROR, "opendir(%s) failed", dirpath);
		return;
	}

	struct wakeman_dir_cache inv;
	dir_cache_init(&inv);
	dir_cache_load(&inv, dirpath);

	struct dirent *de;
	char path[PATH_MAX];

	while ((de = readdir(d)) != NULL) {
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
			continue;
		}

		// skip our own db file
		if (strcmp(de->d_name, ".wakeman-dircache") == 0) {
			continue;
		}

		// -4 to accomodate for .url files
		int n = snprintf(path, sizeof(path) - 4, "%s/%s", dirpath, de->d_name);
		if (n < 0 || n >= (int)sizeof(path)) {
			wakeman_log(LOG_ERROR, "Path too long, skipping: %s/%s",
			            dirpath, de->d_name);
			continue;
		}

		// Fast path: skip common text files first
		const char *ext = strrchr(de->d_name, '.');
		if (ext && (
			!strcasecmp(ext, ".url") ||
			!strcasecmp(ext, ".txt") ||
			!strcasecmp(ext, ".json") ||
			!strcasecmp(ext, ".log")
		)) {
			continue;
		}

		// if already known-bad → skip without any syscalls
		bool existing_valid;
		if (dir_cache_lookup(&inv, de->d_name, &existing_valid)) {
			if (existing_valid) {
				playlist_append(&state->playlist, path);
			}
			continue;
		}

		struct stat st;
		if (stat(path, &st) != 0) {
			wakeman_log_errno(LOG_ERROR, "stat(%s) failed", path);
			dir_cache_add(&inv, de->d_name, false);
			continue;
		}

		// Skip zero-byte files (inode/x-empty)
		if (st.st_size == 0) {
			wakeman_log(LOG_DEBUG, "Skipping zero-length file %s", path);
			dir_cache_add(&inv, de->d_name, false);
			continue;
		}

		// Optional heuristic: likely broken media if too small
		if (st.st_size < 4096) {
			wakeman_log(LOG_DEBUG, "Skipping tiny file %s (%jd bytes)", path, (intmax_t)st.st_size);
			dir_cache_add(&inv, de->d_name, false);
			continue;
		}

		if (S_ISDIR(st.st_mode)) {
			wakeman_scan_dir(state, path);
			continue;
		}

		if (!S_ISREG(st.st_mode)) {
			dir_cache_add(&inv, de->d_name, false);
			continue;
		}

		if (!wakeman_is_media_mime(path)) {
			dir_cache_add(&inv, de->d_name, false);
			continue;
		}

		dir_cache_add(&inv, de->d_name, true);
		playlist_append(&state->playlist, path);
	}

	dir_cache_free(&inv);
	closedir(d);
}

enum wakeman_sort_mode g_sort_mode_for_qsort;

int wakeman_playlist_cmp(const void *pa, const void *pb) {
	const struct wakeman_playlist_item *a =
		*(struct wakeman_playlist_item * const *)pa;
	const struct wakeman_playlist_item *b =
		*(struct wakeman_playlist_item * const *)pb;

	if (!a || !b) {
		return (a != NULL) - (b != NULL);
	}

	if (g_sort_mode_for_qsort == WAKEMAN_SORT_NAME ||
	    g_sort_mode_for_qsort == WAKEMAN_SORT_NAME_DESC) {
		int cmp = strcmp(a->path, b->path);
		return (g_sort_mode_for_qsort == WAKEMAN_SORT_NAME) ? cmp : -cmp;
	}

	// mtime / ctime
	struct stat sa = {0}, sb = {0};
	if (stat(a->path, &sa) != 0 || stat(b->path, &sb) != 0) {
		// fall back to name
		int cmp = strcmp(a->path, b->path);
		return cmp;
	}

	time_t ta, tb;
	if (g_sort_mode_for_qsort == WAKEMAN_SORT_MTIME ||
	    g_sort_mode_for_qsort == WAKEMAN_SORT_MTIME_DESC) {
		ta = sa.st_mtime;
		tb = sb.st_mtime;
	} else {
		ta = sa.st_ctime;
		tb = sb.st_ctime;
	}

	if (ta < tb) return (g_sort_mode_for_qsort == WAKEMAN_SORT_MTIME ||
	                     g_sort_mode_for_qsort == WAKEMAN_SORT_CTIME) ? -1 : 1;
	if (ta > tb) return (g_sort_mode_for_qsort == WAKEMAN_SORT_MTIME ||
	                     g_sort_mode_for_qsort == WAKEMAN_SORT_CTIME) ? 1 : -1;
	return 0;
}

static void wakeman_sort_playlist(struct wakeman_state *state) {
	if (wl_list_empty(&state->playlist)) {
		state->current = NULL;
		return;
	}

	// Count items
	size_t count = 0;
	struct wakeman_playlist_item *item;
	wl_list_for_each(item, &state->playlist, link) {
		count++;
	}

	struct wakeman_playlist_item **items =
		calloc(count, sizeof(*items));
	if (!items) {
		wakeman_log(LOG_ERROR, "Out of memory sorting playlist");
		return;
	}

	size_t idx = 0;
	wl_list_for_each(item, &state->playlist, link) {
		items[idx++] = item;
	}

	if (state->sort_mode == WAKEMAN_SORT_SHUFFLE) {
		// Fisher–Yates
		for (size_t i = count - 1; i > 0; --i) {
			size_t j = (size_t)(rand() % (int)(i + 1));
			struct wakeman_playlist_item *tmp = items[i];
			items[i] = items[j];
			items[j] = tmp;
		}
	} else {
		g_sort_mode_for_qsort = state->sort_mode;
		qsort(items, count, sizeof(*items), wakeman_playlist_cmp);
	}

	wl_list_init(&state->playlist);
	for (size_t i = 0; i < count; ++i) {
		wl_list_insert(state->playlist.prev, &items[i]->link); // append
	}

	state->current = (count > 0) ? items[0] : NULL;

	free(items);
}

void wakeman_build_playlist(struct wakeman_state *state) {
	wakeman_clear_playlist(state);

	if (!state->root_path) {
		return;
	}

	struct stat st;
	if (stat(state->root_path, &st) != 0) {
		wakeman_log_errno(LOG_ERROR, "stat(%s) failed", state->root_path);
		return;
	}

	if (S_ISDIR(st.st_mode)) {
		wakeman_scan_dir(state, state->root_path);
	} else {
		playlist_append(&state->playlist, state->root_path);
	}

	wakeman_sort_playlist(state);
}

