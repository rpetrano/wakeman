#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include <sys/stat.h>

#include "playlist.h"
#include "log.h"

int wakeman_is_supported_file(const char *path) {
	// simplest: extension-based
	const char *ext = strrchr(path, '.');
	if (!ext) return false;
	ext++;
	// You decide: e.g. png/jpg/jpeg/gif/webp + mp4/mkv/webm/avi
	if (!strcasecmp(ext, "png") ||
	    !strcasecmp(ext, "jpg") ||
	    !strcasecmp(ext, "jpeg")) {
		return 0;
	}
	if (!strcasecmp(ext, "mp4") ||
	    !strcasecmp(ext, "mkv") ||
	    !strcasecmp(ext, "webm")) {
		return 1;
	}
	return -1;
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

void wakeman_scan_dir(struct wakeman_state *state, const char *dirpath) {
	DIR *d = opendir(dirpath);
	if (!d) {
		wakeman_log_errno(LOG_ERROR, "opendir(%s) failed", dirpath);
		return;
	}

	struct dirent *de;
	char path[PATH_MAX];

	while ((de = readdir(d)) != NULL) {
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
			continue;
		}

		int n = snprintf(path, sizeof(path), "%s/%s", dirpath, de->d_name);
		if (n < 0 || n >= (int)sizeof(path)) {
			wakeman_log(LOG_ERROR, "Path too long, skipping: %s/%s",
			            dirpath, de->d_name);
			continue;
		}

		struct stat st;
		if (stat(path, &st) != 0) {
			wakeman_log_errno(LOG_ERROR, "stat(%s) failed", path);
			continue;
		}

		if (S_ISDIR(st.st_mode)) {
			wakeman_scan_dir(state, path);
		} else if (S_ISREG(st.st_mode)) {
			int type = wakeman_is_supported_file(path);
			if (type < 0) {
				wakeman_log(LOG_INFO, "Skipping unsupported file %s", path);
				continue;
			}

			struct wakeman_playlist_item *item =
				calloc(1, sizeof(*item));
			if (!item) {
				wakeman_log(LOG_ERROR, "Out of memory");
				continue;
			}

			item->path = strdup(path);
			item->is_video = type == 1;

			char url_path[PATH_MAX];
			n = snprintf(url_path, sizeof(url_path), "%s.url", path);
			if (n > 0 && n < (int)sizeof(url_path) &&
			    access(url_path, R_OK) == 0) {
				item->url_path = strdup(url_path);
			}

			wl_list_insert(&state->playlist, &item->link);
		}
	}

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
        int type = wakeman_is_supported_file(state->root_path);
		if (type < 0) {
			wakeman_log(LOG_INFO, "Skipping unsupported %s", state->root_path);
			return;
		}
		struct wakeman_playlist_item *item = calloc(1, sizeof(*item));
		if (!item) {
			wakeman_log(LOG_ERROR, "Out of memory building playlist");
			return;
		}
		item->is_video = type == 1;
		item->path = strdup(state->root_path);

		char url_path[PATH_MAX];
		int n = snprintf(url_path, sizeof(url_path), "%s.url",
		                 state->root_path);
		if (n > 0 && n < (int)sizeof(url_path) &&
		    access(url_path, R_OK) == 0) {
			item->url_path = strdup(url_path);
		}

		wl_list_insert(&state->playlist, &item->link);
	}

    // TODO: remove when it works:
    //
    size_t count = 0;
    struct wakeman_playlist_item *it;
    wl_list_for_each(it, &state->playlist, link) {
        count++;
    }
    wakeman_log(LOG_INFO, "Playlist built from '%s' with %zu items",
                state->root_path, count);

    // leave this:
	wakeman_sort_playlist(state);
}

