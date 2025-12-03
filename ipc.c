#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>

#include "log.h"
#include "struct.h"
#include "common.h"
#include "playlist.h"
#include "mpv-backend.h"
#include "wayland.h"   // for render_frame()

// ----------------- helpers local to ipc.c -----------------

static struct wakeman_ipc_output_config *wakeman_get_global_config(
		struct wakeman_state *state) {
	if (wl_list_empty(&state->configs)) {
		return NULL;
	}
	struct wakeman_ipc_output_config *cfg;
	cfg = wl_container_of(state->configs.next, cfg, link);
	return cfg;
}

static const char *wakeman_sort_mode_name(enum wakeman_sort_mode m) {
	switch (m) {
	case WAKEMAN_SORT_MTIME:      return "mtime";
	case WAKEMAN_SORT_MTIME_DESC: return "mtime_desc";
	case WAKEMAN_SORT_CTIME:      return "ctime";
	case WAKEMAN_SORT_CTIME_DESC: return "ctime_desc";
	case WAKEMAN_SORT_NAME:       return "name";
	case WAKEMAN_SORT_NAME_DESC:  return "name_desc";
	case WAKEMAN_SORT_SHUFFLE:    return "shuffle";
	default:                      return "unknown";
	}
}

static const char *wakeman_background_mode_name(enum background_mode m) {
	switch (m) {
	case BACKGROUND_MODE_STRETCH: return "stretch";
	case BACKGROUND_MODE_FILL:    return "fill";
	case BACKGROUND_MODE_FIT:     return "fit";
	case BACKGROUND_MODE_CENTER:  return "center";
	case BACKGROUND_MODE_TILE:    return "tile";
	default:                      return "invalid";
	}
}

static enum background_mode wakeman_next_mode(enum background_mode m) {
	switch (m) {
	case BACKGROUND_MODE_STRETCH: return BACKGROUND_MODE_FILL;
	case BACKGROUND_MODE_FILL:    return BACKGROUND_MODE_FIT;
	case BACKGROUND_MODE_FIT:     return BACKGROUND_MODE_CENTER;
	case BACKGROUND_MODE_CENTER:  return BACKGROUND_MODE_TILE;
	case BACKGROUND_MODE_TILE:    return BACKGROUND_MODE_STRETCH;
	case BACKGROUND_MODE_INVALID:
	default:
		return BACKGROUND_MODE_FIT;
	}
}

// ----------------- public: listen socket -----------------

int wakeman_ipc_listen(void) {
	char path[108]; // UNIX sun_path limit
	wakeman_get_socket_path(path, sizeof(path));

	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		wakeman_log_errno(LOG_ERROR, "socket() failed");
		return -1;
	}

	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;

	// Clean up stale socket path first
	unlink(path);

	if (strlen(path) >= sizeof(addr.sun_path)) {
		wakeman_log(LOG_ERROR, "Socket path too long: %s", path);
		close(fd);
		return -1;
	}
	strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		wakeman_log_errno(LOG_ERROR, "bind(%s) failed", path);
		close(fd);
		return -1;
	}

	if (listen(fd, 16) < 0) {
		wakeman_log_errno(LOG_ERROR, "listen() failed");
		close(fd);
		return -1;
	}

	wakeman_log(LOG_INFO, "IPC listening on %s", path);
	return fd;
}

// ----------------- public: reload + redraw -----------------

void wakeman_reload_current_media(struct wakeman_state *state) {
	struct wakeman_playlist_item *item = state->current;
	struct wakeman_ipc_output_config *cfg =
		wakeman_get_global_config(state);

	wakeman_log(LOG_INFO, "Reloading media for current item %s",
			item ? item->path : "(none)");

	if (!cfg) {
		wakeman_log(LOG_ERROR, "No global config to load media into");
		return;
	}

	// Stop any previous playback if no item
	if (!item) {
		if (state->mpv) {
			wakeman_mpv_stop(state->mpv);
		}
		cfg->type = WAKEMAN_BG_COLOR;
		goto out;
	}

	// We let mpv figure out if it's image/video/whatever.
	if (state->mpv) {
		wakeman_mpv_load_file(state->mpv, item->path);
		wakeman_mpv_set_muted(state->mpv, state->muted);
		wakeman_mpv_set_mode(state->mpv, state->mode);
		cfg->type = WAKEMAN_BG_MEDIA;
	} else {
		cfg->type = WAKEMAN_BG_COLOR;
	}

out:
	// Trigger redraw of all outputs
	struct wakeman_output *output;
	wl_list_for_each(output, &state->outputs, link) {
		if (output->layer_surface) {
			render_frame(output);
		}
	}
}

// ----------------- IPC replies + commands -----------------

static void wakeman_ipc_send_all(int fd, const char *buf, size_t len) {
	while (len > 0) {
		ssize_t w = write(fd, buf, len);
		if (w < 0) {
			if (errno == EINTR) {
				continue;
			}
			wakeman_log_errno(LOG_ERROR, "write(status) failed");
			return;
		}
		buf += (size_t)w;
		len -= (size_t)w;
	}
}

static void wakeman_ipc_send_status(struct wakeman_state *state, int client_fd) {
	if (client_fd < 0) {
		wakeman_log(LOG_ERROR, "client_fd not set on wakeman_ipc_send_status");
		return;
	}

	size_t playlist_size = 0;
	size_t current_index = (size_t)-1;
	struct wakeman_playlist_item *it;
	size_t i = 0;

	wl_list_for_each(it, &state->playlist, link) {
		if (it == state->current) {
			current_index = i;
		}
		++playlist_size;
		++i;
	}

	const char *current_path = state->current ? state->current->path : "";
	const char *current_type = state->current ? "media" : "none";

	uint32_t rgb = (state->color >> 8) & 0xFFFFFF;

	char idxbuf[32];
	const char *idx_str = "-";
	if (current_index != (size_t)-1) {
		snprintf(idxbuf, sizeof(idxbuf), "%zu", current_index);
		idx_str = idxbuf;
	}

	char buf[1024];
	int n = snprintf(
		buf, sizeof(buf),
		"root_path=%s\n"
		"sort_mode=%s\n"
		"mode=%s\n"
		"color=#%06X\n"
		"muted=%s\n"
		"playlist_size=%zu\n"
		"current_index=%s\n"
		"current_path=%s\n"
		"current_type=%s\n",
		state->root_path ? state->root_path : "",
		wakeman_sort_mode_name(state->sort_mode),
		wakeman_background_mode_name(state->mode),
		rgb,
		state->muted ? "true" : "false",
		playlist_size,
		idx_str,
		current_path,
		current_type
	);

	if (n <= 0) {
		return;
	}
	if ((size_t)n > sizeof(buf)) {
		n = (int)sizeof(buf);
	}

	wakeman_ipc_send_all(client_fd, buf, (size_t)n);
}

static void wakeman_handle_command(struct wakeman_state *state, const char *line, int client_fd) {
	if (strncmp(line, "SET_DIR ", 8) == 0) {
		const char *path = line + 8;
		free(state->root_path);
		state->root_path = strdup(path);
		wakeman_build_playlist(state);
		wakeman_reload_current_media(state);
		return;
	}

	if (strncmp(line, "SET_SORT ", 9) == 0) {
		const char *mode = line + 9;
		state->sort_mode = parse_sort_mode(mode);
		wakeman_build_playlist(state);
		wakeman_reload_current_media(state);
		return;
	}

	if (strncmp(line, "SET_COLOR ", 10) == 0) {
		const char *color = line + 10;
		state->color = parse_color(color);

		struct wakeman_ipc_output_config *cfg = wakeman_get_global_config(state);
		if (cfg) {
			cfg->color = state->color;
		}
		struct wakeman_output *output;
		wl_list_for_each(output, &state->outputs, link) {
			if (output->layer_surface) {
				render_frame(output);
			}
		}
		return;
	}

	if (strncmp(line, "EXIT", 4) == 0 || strncmp(line, "SHUTDOWN", 8) == 0) {
		wakeman_log(LOG_INFO, "Recieved EXIT, terminating");
		state->run_display = false;
		return;
	}

	if (strncmp(line, "STATUS", 6) == 0) {
		wakeman_ipc_send_status(state, client_fd);
		return;
	}

	if (strncmp(line, "SET_MODE ", 9) == 0) {
		const char *m = line + 9;
		enum background_mode mode = parse_background_mode(m);
		if (mode != BACKGROUND_MODE_INVALID) {
			state->mode = mode;
			struct wakeman_ipc_output_config *cfg = wakeman_get_global_config(state);
			if (cfg) {
				cfg->mode = state->mode;
			}
			if (state->mpv) {
				wakeman_mpv_set_mode(state->mpv, state->mode);
			}
		}
		struct wakeman_output *output;
		wl_list_for_each(output, &state->outputs, link) {
			if (output->layer_surface) {
				render_frame(output);
			}
		}
		return;
	}

	if (strcmp(line, "NEXT_MODE") == 0) {
		state->mode = wakeman_next_mode(state->mode);

		struct wakeman_ipc_output_config *cfg = wakeman_get_global_config(state);
		if (cfg) {
			cfg->mode = state->mode;
		}
		if (state->mpv) {
			wakeman_mpv_set_mode(state->mpv, state->mode);
		}

		struct wakeman_output *output;
		wl_list_for_each(output, &state->outputs, link) {
			if (output->layer_surface) {
				render_frame(output);
			}
		}
		return;
	}

	if (strcmp(line, "NEXT") == 0) {
		if (wl_list_empty(&state->playlist)) {
			return;
		}
		if (!state->current) {
			state->current = wl_container_of(
				state->playlist.next,
				state->current, link);
		} else {
			struct wl_list *head = &state->playlist;
			struct wl_list *next = state->current->link.next;
			if (next == head) {
				next = head->next; // wrap
			}
			state->current = wl_container_of(
				next, state->current, link);
		}
		wakeman_reload_current_media(state);
		return;
	}

	if (strcmp(line, "PREVIOUS") == 0) {
		if (wl_list_empty(&state->playlist)) {
			return;
		}
		if (!state->current) {
			state->current = wl_container_of(
				state->playlist.prev,
				state->current, link);
		} else {
			struct wl_list *head = &state->playlist;
			struct wl_list *prev = state->current->link.prev;
			if (prev == head) {
				prev = head->prev; // wrap
			}
			state->current = wl_container_of(
				prev, state->current, link);
		}
		wakeman_reload_current_media(state);
		return;
	}

	if (strcmp(line, "OPEN_URL") == 0) {
		struct wakeman_playlist_item *item = state->current;
		if (!item || !item->url_path) {
			wakeman_log(LOG_INFO, "No URL file for current item");
			return;
		}

		FILE *f = fopen(item->url_path, "r");
		if (!f) {
			wakeman_log_errno(LOG_ERROR, "fopen(%s) failed", item->url_path);
			return;
		}

		char url[2048];
		if (!fgets(url, sizeof(url), f)) {
			fclose(f);
			wakeman_log(LOG_ERROR, "Failed to read URL from %s", item->url_path);
			return;
		}
		fclose(f);

		url[strcspn(url, "\r\n")] = '\0';
		if (url[0] == '\0') {
			wakeman_log(LOG_ERROR, "Empty URL in %s", item->url_path);
			return;
		}

		pid_t pid = fork();
		if (pid == 0) {
			execlp("xdg-open", "xdg-open", url, (char *)NULL);
			execlp("firefox", "firefox", url, (char *)NULL);
			_exit(127);
		} else if (pid < 0) {
			wakeman_log_errno(LOG_ERROR, "fork() failed");
		}
		return;
	}

	if (strcmp(line, "TOGGLE_MUTE") == 0) {
		state->muted = !state->muted;
		if (state->mpv) {
			wakeman_mpv_set_muted(state->mpv, state->muted);
		}
		return;
	}

	if (strcmp(line, "DELETE_CURRENT") == 0) {
		struct wakeman_playlist_item *item = state->current;
		if (!item) {
			return;
		}

		struct wl_list *head = &state->playlist;
		struct wl_list *next = item->link.next;
		if (next == head) {
			next = head->next;
		}
		if (next != head) {
			state->current = wl_container_of(
				next, state->current, link);
		} else {
			state->current = NULL;
		}

		wl_list_remove(&item->link);

		if (item->path && unlink(item->path) != 0) {
			wakeman_log_errno(LOG_ERROR, "unlink(%s) failed", item->path);
		}
		if (item->url_path && unlink(item->url_path) != 0) {
			if (errno != ENOENT) {
				wakeman_log_errno(LOG_ERROR, "unlink(%s) failed", item->url_path);
			}
		}

		free(item->path);
		free(item->url_path);
		free(item);

		wakeman_reload_current_media(state);
		return;
	}

	wakeman_log(LOG_ERROR, "Unknown IPC command: '%s'", line);
}

// ----------------- public: client handling -----------------

void wakeman_ipc_handle_client(int listen_fd, struct wakeman_state *state) {
	int client = accept(listen_fd, NULL, NULL);
	if (client < 0) {
		wakeman_log_errno(LOG_ERROR, "accept() failed");
		return;
	}

	char buf[1024];
	ssize_t n;
	size_t used = 0;

	while ((n = read(client, buf + used, sizeof(buf) - 1 - used)) > 0) {
		used += (size_t)n;
		if (used >= sizeof(buf) - 1 || strchr(buf, '\n') != NULL) {
			break;
		}
	}

	buf[used] = '\0';

	char *line = buf;
	while (line && *line) {
		char *nl = strchr(line, '\n');
		if (nl) {
			*nl = '\0';
		}

		if (*line != '\0') {
			wakeman_log(LOG_DEBUG, "IPC command: '%s'", line);
			wakeman_handle_command(state, line, client);
		}

		if (!nl) {
			break;
		}
		line = nl + 1;
	}

	close(client);
}

