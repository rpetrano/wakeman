#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <ctype.h>
#include <getopt.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wayland-client.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <time.h>

#include "cairo.h"
#include "log.h"
#include "pool-buffer.h"
#include "background-image.h"
#include "background-video.h"
#include "struct.h"
#include "playlist.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

static const struct wl_callback_listener frame_listener;

static void wakeman_video_maybe_advance(struct wakeman_video_player *p, uint32_t now_ms)
{
	// first frame or no timing info yet → force decode
	if (now_ms == 0 || p->last_presentation_ms == 0) {
		if (wakeman_video_decode_next(p) == 0) {
			p->last_presentation_ms = now_ms;
		}
		return;
	}

	uint32_t delta = now_ms - p->last_presentation_ms;
	if (delta < p->frame_duration_ms) {
		// not time yet, keep current frame
		return;
	}

	int r = wakeman_video_decode_next(p);
	if (r == 0) {
		p->last_presentation_ms = now_ms;
	} else {
        // TODO: WTF is this shit here, this is done in background-video.c... Not needed
		// EOF or error – simple loop behavior
		wakeman_log(LOG_DEBUG, "Video EOF or error (%d), looping", r);
	}
}

static void render_frame(struct wakeman_output *output) {
	int buffer_width = output->width * output->scale,
		buffer_height = output->height * output->scale;

	if (buffer_width <= 0 || buffer_height <= 0) {
		wakeman_log(LOG_DEBUG,
				"Skipping render for %s with invalid size %dx%d",
				output->name ? output->name : "(unnamed)",
				buffer_width, buffer_height);
		return;
	}

	wakeman_log(LOG_IMPORTANCE_LAST, "Rendering frame for %s (%ux%u, scale %d)",
			output->name ? output->name : "(unnamed)",
			buffer_width, buffer_height, output->scale);

	output->current_buffer = get_next_buffer(output->state->shm,
			output->buffers, buffer_width, buffer_height);
	if (!output->current_buffer) {
		return;
	}

	wakeman_log(LOG_IMPORTANCE_LAST,
			"Rendering frame for %s (%dx%d, scale %d), type=%d, color=0x%08x",
			output->name ? output->name : "(unnamed)",
			buffer_width, buffer_height, output->scale,
			output->config ? (int) (output->config->type) : -1,
			output->config ? output->config->color : 0);

	cairo_t *cairo = output->current_buffer->cairo;
	cairo_save(cairo);
	cairo_set_operator(cairo, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cairo);
	cairo_restore(cairo);

	if (output->config->color) {
		cairo_set_source_u32(cairo, output->config->color);
		cairo_paint(cairo);
	}

	if (output->config->type == WAKEMAN_BG_VIDEO &&
		output->config->player) {

		uint32_t now_ms = output->last_frame_time;
		wakeman_video_maybe_advance(output->config-> player, now_ms);

		cairo_surface_t *frame =
			wakeman_video_frame_surface(output->config->player);

		if (frame) {
			render_background_image(
					cairo,
					frame,
					output->config->mode,
					buffer_width,
					buffer_height
					);
			cairo_surface_destroy(frame);
		} else {
			// TODO: idk what to do here, but this doesn't make any sense
			cairo_set_source_u32(cairo, output->config->color);
			cairo_paint(cairo);
		}
	}

	if (output->config->type == WAKEMAN_BG_IMAGE &&
		output->config->image) {
		render_background_image(cairo, output->config->image,
				output->config->mode, buffer_width, buffer_height);
	}

	wl_surface_set_buffer_scale(output->surface, output->scale);
	wl_surface_attach(output->surface, output->current_buffer->buffer, 0, 0);
	wl_surface_damage_buffer(output->surface, 0, 0, INT32_MAX, INT32_MAX);

	// Always schedule the *next* frame for video:
	if (output->config->type == WAKEMAN_BG_VIDEO) {
		if (output->frame_callback) {
			wl_callback_destroy(output->frame_callback);
			output->frame_callback = NULL;
		}
		output->frame_callback = wl_surface_frame(output->surface);
		wl_callback_add_listener(output->frame_callback,
				&frame_listener, output);
	}

	wl_surface_commit(output->surface);

	if (wl_display_flush(output->state->display) < 0) {
		wakeman_log_errno(LOG_ERROR, "wl_display_flush failed");
	}
}

static void destroy_wakeman_output(struct wakeman_output *output) {
	if (!output) {
		return;
	}
	wl_list_remove(&output->link);
	if (output->layer_surface != NULL) {
		zwlr_layer_surface_v1_destroy(output->layer_surface);
	}
	if (output->surface != NULL) {
		wl_surface_destroy(output->surface);
	}
	zxdg_output_v1_destroy(output->xdg_output);
	wl_output_destroy(output->wl_output);
	destroy_buffer(&output->buffers[0]);
	destroy_buffer(&output->buffers[1]);
	free(output->name);
	free(output->identifier);
	free(output);
}

static void layer_surface_configure(void *data,
		struct zwlr_layer_surface_v1 *surface,
		uint32_t serial, uint32_t width, uint32_t height) {
	struct wakeman_output *output = data;
	output->width = width;
	output->height = height;
	zwlr_layer_surface_v1_ack_configure(surface, serial);
	render_frame(output);
}

static void layer_surface_closed(void *data,
		struct zwlr_layer_surface_v1 *surface) {
	struct wakeman_output *output = data;
	wakeman_log(LOG_DEBUG, "Destroying output %s (%s)",
			output->name, output->identifier);
	destroy_wakeman_output(output);
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
	.configure = layer_surface_configure,
	.closed = layer_surface_closed,
};

static void output_geometry(void *data, struct wl_output *output, int32_t x,
		int32_t y, int32_t width_mm, int32_t height_mm, int32_t subpixel,
		const char *make, const char *model, int32_t transform) {
	// Who cares
}

static void output_mode(void *data, struct wl_output *output, uint32_t flags,
		int32_t width, int32_t height, int32_t refresh) {
	// Who cares
}

static void output_done(void *data, struct wl_output *output) {
	// Who cares
}

static void output_scale(void *data, struct wl_output *wl_output,
		int32_t scale) {
	struct wakeman_output *output = data;
	output->scale = scale;
	if (output->state->run_display && output->width > 0 && output->height > 0) {
		render_frame(output);
	}
}

static const struct wl_output_listener output_listener = {
	.geometry = output_geometry,
	.mode = output_mode,
	.done = output_done,
	.scale = output_scale,
};

static void xdg_output_handle_logical_position(void *data,
		struct zxdg_output_v1 *xdg_output, int32_t x, int32_t y) {
	// Who cares
}

static void xdg_output_handle_logical_size(void *data,
		struct zxdg_output_v1 *xdg_output, int32_t width, int32_t height) {
	// Who cares
}

static void find_config(struct wakeman_output *output, const char *name) {
	struct wakeman_ipc_output_config *config = NULL;
	wl_list_for_each(config, &output->state->configs, link) {
		if (strcmp(config->output, name) == 0) {
			output->config = config;
			return;
		} else if (!output->config && strcmp(config->output, "*") == 0) {
			output->config = config;
		}
	}
}

static void xdg_output_handle_name(void *data,
		struct zxdg_output_v1 *xdg_output, const char *name) {
	struct wakeman_output *output = data;
	output->name = strdup(name);

	wakeman_log(LOG_DEBUG, "xdg_output_handle_name %s", name);

	// If description was sent first, the config may already be populated. If
	// there is an identifier config set, keep it.
	if (!output->config || strcmp(output->config->output, "*") == 0) {
		find_config(output, name);
	}
}

static void xdg_output_handle_description(void *data,
		struct zxdg_output_v1 *xdg_output, const char *description) {
	struct wakeman_output *output = data;

	// wlroots currently sets the description to `make model serial (name)`
	// If this changes in the future, this will need to be modified.
	char *paren = strrchr(description, '(');
	if (paren) {
		size_t length = paren - description;
		output->identifier = malloc(length);
		if (!output->identifier) {
			wakeman_log(LOG_ERROR, "Failed to allocate output identifier");
			return;
		}
		strncpy(output->identifier, description, length);
		output->identifier[length - 1] = '\0';

		find_config(output, output->identifier);
	}
}

static void create_layer_surface(struct wakeman_output *output) {
	output->surface = wl_compositor_create_surface(output->state->compositor);
	assert(output->surface);

	wakeman_log(LOG_DEBUG, "create_layer_surface");

	// Empty input region
	struct wl_region *input_region =
		wl_compositor_create_region(output->state->compositor);
	assert(input_region);
	wl_surface_set_input_region(output->surface, input_region);
	wl_region_destroy(input_region);

	output->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
			output->state->layer_shell, output->surface, output->wl_output,
			ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "background");
	assert(output->layer_surface);

	zwlr_layer_surface_v1_set_size(output->layer_surface, 0, 0);
	zwlr_layer_surface_v1_set_anchor(output->layer_surface,
			ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
			ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
			ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
			ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
	zwlr_layer_surface_v1_set_exclusive_zone(output->layer_surface, -1);
	zwlr_layer_surface_v1_add_listener(output->layer_surface,
			&layer_surface_listener, output);
	wl_surface_commit(output->surface);

	if (output->config &&
		output->config->type == WAKEMAN_BG_VIDEO &&
		output->config->player) {

		output->frame_callback = wl_surface_frame(output->surface);
		wl_callback_add_listener(
			output->frame_callback, &frame_listener, output);
	}
}

static void xdg_output_handle_done(void *data,
		struct zxdg_output_v1 *xdg_output) {
	struct wakeman_output *output = data;
	wakeman_log(LOG_DEBUG, "xdg_output_handle_dones");
	if (!output->config) {
		wakeman_log(LOG_DEBUG, "Could not find config for output %s (%s)",
				output->name, output->identifier);
		destroy_wakeman_output(output);
	} else if (!output->layer_surface) {
		wakeman_log(LOG_DEBUG, "Found config %s for output %s (%s)",
				output->config->output, output->name, output->identifier);
		create_layer_surface(output);
	}
}

static const struct zxdg_output_v1_listener xdg_output_listener = {
	.logical_position = xdg_output_handle_logical_position,
	.logical_size = xdg_output_handle_logical_size,
	.name = xdg_output_handle_name,
	.description = xdg_output_handle_description,
	.done = xdg_output_handle_done,
};

static void handle_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct wakeman_state *state = data;
	wakeman_log(LOG_IMPORTANCE_LAST, "handle_global %d", name);
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		state->compositor =
			wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		state->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, wl_output_interface.name) == 0) {
		struct wakeman_output *output = calloc(1, sizeof(struct wakeman_output));
		output->state = state;
		output->wl_name = name;
		output->wl_output =
			wl_registry_bind(registry, name, &wl_output_interface, 3);
		wl_output_add_listener(output->wl_output, &output_listener, output);
		wl_list_insert(&state->outputs, &output->link);

		if (state->run_display) {
			output->xdg_output = zxdg_output_manager_v1_get_xdg_output(
				state->xdg_output_manager, output->wl_output);
			zxdg_output_v1_add_listener(output->xdg_output,
				&xdg_output_listener, output);
		}
	} else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
		state->layer_shell =
			wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(interface, zxdg_output_manager_v1_interface.name) == 0) {
		state->xdg_output_manager = wl_registry_bind(registry, name,
			&zxdg_output_manager_v1_interface, 2);
	}
}

static void handle_global_remove(void *data, struct wl_registry *registry,
		uint32_t name) {
	struct wakeman_state *state = data;
	struct wakeman_output *output, *tmp;
	wl_list_for_each_safe(output, tmp, &state->outputs, link) {
		if (output->wl_name == name) {
			wakeman_log(LOG_DEBUG, "Destroying output %s (%s)",
					output->name, output->identifier);
			destroy_wakeman_output(output);
			break;
		}
	}
}

static const struct wl_registry_listener registry_listener = {
	.global = handle_global,
	.global_remove = handle_global_remove,
};


static void frame_handle_done(void *data, struct wl_callback *cb,
                              uint32_t time) {
    struct wakeman_output *output = data;

    wl_callback_destroy(cb);
    output->frame_callback = NULL;
    output->last_frame_time = time;

    render_frame(output);

    // request next frame callback
    output->frame_callback = wl_surface_frame(output->surface);
    wl_callback_add_listener(output->frame_callback, &frame_listener, output);
}

static const struct wl_callback_listener frame_listener = {
    .done = frame_handle_done,
};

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

static void wakeman_parse_daemon_args(int argc, char **argv,
		struct wakeman_state *state) {

	static struct option long_opts[] = {
		{"dir",   required_argument, NULL, 'd'},
		{"sort",  required_argument, NULL, 's'},
		{"color", required_argument, NULL, 'c'},
		{"mode",  required_argument, NULL, 'm'},
		{"mute",  no_argument,       NULL, 'M'},
		{0, 0, 0, 0}
	};

	int c;
	while ((c = getopt_long(argc, argv, "d:s:c:m:M", long_opts, NULL)) != -1) {
		switch (c) {
		case 'd':
			free(state->root_path);
			state->root_path = strdup(optarg);
			break;
		case 's':
			state->sort_mode = parse_sort_mode(optarg);
			break;
		case 'c':
			state->color = parse_color(optarg);
			break;
		case 'm':
			state->mode = parse_background_mode(optarg);
			break;
		case 'M':
			state->muted = true;
			break;
		default:
			// TODO: print usage + exit
			break;
		}
	}
}

static int wakeman_ipc_listen(void) {
	char path[108]; // UNIX sun_path limit
	wakeman_get_socket_path(path, sizeof(path));

	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		wakeman_log_errno(LOG_ERROR, "socket() failed");
		return -1;
	}

	struct sockaddr_un addr = {0};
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


static struct wakeman_ipc_output_config *wakeman_get_global_config(
		struct wakeman_state *state) {
	if (wl_list_empty(&state->configs)) {
		return NULL;
	}
	struct wakeman_ipc_output_config *cfg;
	cfg = wl_container_of(state->configs.next, cfg, link);
	return cfg;
}

static void wakeman_reload_current_media(struct wakeman_state *state) {
	struct wakeman_playlist_item *item = state->current;
	struct wakeman_ipc_output_config *cfg =
		wakeman_get_global_config(state);

	wakeman_log(LOG_INFO, "Reloading media for current item %s",
			item ? item->path : "(none)");

	if (!cfg) {
		wakeman_log(LOG_ERROR, "No global config to load media into");
		return;
	}

	// Clear old media
	if (cfg->image) {
		cairo_surface_destroy(cfg->image);
		cfg->image = NULL;
	}
	if (cfg->player) {
		wakeman_video_close(cfg->player);
		cfg->player = NULL;
	}

	if (!item) {
		cfg->type = WAKEMAN_BG_COLOR;
		goto out;
	}

	if (item->is_video) {
		cfg->type = WAKEMAN_BG_VIDEO;
		cfg->player = wakeman_video_open(item->path);
		if (!cfg->player) {
			wakeman_log(LOG_ERROR, "Failed to open video %s", item->path);
			cfg->type = WAKEMAN_BG_COLOR;
		}
	} else {
		cfg->type = WAKEMAN_BG_IMAGE;
		cfg->image = load_background_image(item->path);
		if (!cfg->image) {
			wakeman_log(LOG_ERROR, "Failed to load image %s", item->path);
			cfg->type = WAKEMAN_BG_COLOR;
		}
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
		wakeman_log(LOG_ERROR, "state->ipc_fd not set on wakeman_ipc_send_status");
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
	const char *current_type = "none";
	if (state->current) {
		current_type = state->current->is_video ? "video" : "image";
	}

	uint32_t rgb = (state->color >> 8) & 0xFFFFFF;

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
		(current_index == (size_t)-1) ? "-" : ({ static char idxbuf[32]; snprintf(idxbuf, sizeof(idxbuf), "%zu", current_index), idxbuf; }),
		current_path,
		current_type
	);

	if (n < 0) {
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
		// TODO: why is this duplicated in cfg, and why is state config a list, and why is it a singleton if it's a list
		struct wakeman_ipc_output_config *cfg = wakeman_get_global_config(state);
		if (cfg) {
			cfg->color = state->color;
		}
		// TODO: move to a function:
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

	if (strncmp(line, "STATUS", 10) == 0) {
		wakeman_ipc_send_status(state, client_fd);
		return;
	}

	if (strncmp(line, "SET_MODE ", 9) == 0) {
		const char *m = line + 9;
		enum background_mode mode = parse_background_mode(m);
		if (mode != BACKGROUND_MODE_INVALID) {
			state->mode = mode;
			// TODO: why is this duplicated in cfg, and why is state config a list, and why is it a singleton if it's a list
			struct wakeman_ipc_output_config *cfg = wakeman_get_global_config(state);
			if (cfg) {
				cfg->mode = state->mode;
			}
		}
		// TODO: move to a function:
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
			// TODO: log info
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

		// strip newline(s)
		url[strcspn(url, "\r\n")] = '\0';
		if (url[0] == '\0') {
			wakeman_log(LOG_ERROR, "Empty URL in %s", item->url_path);
			return;
		}

		pid_t pid = fork();
		if (pid == 0) {
			// child
			execlp("xdg-open", "xdg-open", url, (char *)NULL);
			// fallback: try firefox
			execlp("firefox", "firefox", url, (char *)NULL);
			_exit(127);
		} else if (pid < 0) {
			wakeman_log_errno(LOG_ERROR, "fork() failed");
		}
		return;
	}

	if (strcmp(line, "TOGGLE_MUTE") == 0) {
		state->muted = !state->muted;
		return;
	}

	if (strcmp(line, "DELETE_CURRENT") == 0) {
		struct wakeman_playlist_item *item = state->current;
		if (!item) {
			return;
		}

		// decide next current BEFORE removing this node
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

		// remove from list
		wl_list_remove(&item->link);

		// delete files from disk
		if (item->path && unlink(item->path) != 0) {
			wakeman_log_errno(LOG_ERROR, "unlink(%s) failed", item->path);
		}
		if (item->url_path && unlink(item->url_path) != 0) {
			// not fatal
			if (errno != ENOENT) {
				wakeman_log_errno(LOG_ERROR, "unlink(%s) failed", item->url_path);
			}
		}

		free(item->path);
		free(item->url_path);
		free(item);

		// reload new current media (or clear to color)
		wakeman_reload_current_media(state);
		return;
	}

	wakeman_log(LOG_ERROR, "Unknown IPC command: '%s'", line);
}

static void wakeman_ipc_handle_client(int listen_fd, struct wakeman_state *state) {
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
		// TODO: security issue potential
		if (used >= sizeof(buf) - 1 || strchr(buf, '\n') != NULL) {
			break;
		}
	}

	buf[used] = '\0';

	// Split into lines and handle each
	// TODO: this approach is no good, because if the command sent is split between two packets
	// it's going to have partial garbage instead of full command.
	// But it works with the client, sooooo.... next time!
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

int main(int argc, char **argv) {
	// TODO: catch signals and clean-up
	srand((unsigned)time(NULL));
	wakeman_log_init(LOG_DEBUG);

	struct wakeman_state state = {0};
	wl_list_init(&state.configs);
	wl_list_init(&state.outputs);
	wl_list_init(&state.playlist);

	state.mode = BACKGROUND_MODE_FIT; // sane defaults
	state.color = 0x000000FF;
	state.sort_mode = WAKEMAN_SORT_SHUFFLE;
	state.muted = true;
	state.ipc_fd = wakeman_ipc_listen();

	wakeman_parse_daemon_args(argc, argv, &state);
	wakeman_build_playlist(&state);

	// create global config "*"
	struct wakeman_ipc_output_config *cfg =
		calloc(1, sizeof(*cfg));
	if (!cfg) {
		wakeman_log(LOG_ERROR, "Out of memory creating global config");
		return 1;
	}
	cfg->output = strdup("*");
	cfg->type = WAKEMAN_BG_COLOR;
	cfg->color = state.color;
	cfg->mode = state.mode;
	wl_list_insert(&state.configs, &cfg->link);
	wakeman_reload_current_media(&state);

	state.display = wl_display_connect(NULL);
	if (!state.display) {
		wakeman_log(LOG_ERROR, "Unable to connect to the compositor. "
				"If your compositor is running, check or set the "
				"WAYLAND_DISPLAY environment variable.");
		return 1;
	}

	struct wl_registry *registry = wl_display_get_registry(state.display);
	wl_registry_add_listener(registry, &registry_listener, &state);
	wl_display_roundtrip(state.display);
	if (state.compositor == NULL || state.shm == NULL ||
			state.layer_shell == NULL || state.xdg_output_manager == NULL) {
		wakeman_log(LOG_ERROR, "Missing a required Wayland interface");
		return 1;
	}

	struct wakeman_output *output;
	wl_list_for_each(output, &state.outputs, link) {
		output->xdg_output = zxdg_output_manager_v1_get_xdg_output(
			state.xdg_output_manager, output->wl_output);
		zxdg_output_v1_add_listener(output->xdg_output,
			&xdg_output_listener, output);
	}
    wl_display_roundtrip(state.display);

	int wl_fd = wl_display_get_fd(state.display);

	state.run_display = true;
	wl_display_roundtrip(state.display);
	while (state.run_display) {
		struct pollfd fds[2];
		int nfds = 0;

		fds[nfds].fd = wl_fd;
		fds[nfds].events = POLLIN;
		nfds++;

		if (state.ipc_fd >= 0) {
			fds[nfds].fd = state.ipc_fd;
			fds[nfds].events = POLLIN;
			nfds++;
		}

		int ret = poll(fds, nfds, -1);
		if (ret < 0) {
			if (errno == EINTR) {
				continue;
			}
			wakeman_log_errno(LOG_ERROR, "poll() failed");
			break;
		}

		int idx = 0;

		// Wayland events
		if (fds[idx].revents & POLLIN) {
			if (wl_display_dispatch(state.display) == -1) {
				wakeman_log(LOG_ERROR, "Wayland dispatch failed");
				break;
			}
		}
		idx++;

		// IPC events
		if (state.ipc_fd >= 0 && fds[idx].revents & POLLIN) {
			wakeman_log(LOG_IMPORTANCE_LAST, "Received something on a socket");
			wakeman_ipc_handle_client(state.ipc_fd, &state);
		}
	}

	struct wakeman_output *tmp_output;
	wl_list_for_each_safe(output, tmp_output, &state.outputs, link) {
		destroy_wakeman_output(output);
	}

	return 0;
}

