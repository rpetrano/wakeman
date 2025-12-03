#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#include "log.h"
#include "struct.h"
#include "egl-backend.h"
#include "mpv-backend.h"
#include "wayland.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

static const struct wl_callback_listener frame_listener;

void render_frame(struct wakeman_output *output) {
	int buffer_width = output->width * output->scale,
		buffer_height = output->height * output->scale;

	if (buffer_width <= 0 || buffer_height <= 0) {
		wakeman_log(LOG_ERROR,
				"Skipping render for %s with invalid size %dx%d",
				output->name ? output->name : "(unnamed)",
				buffer_width, buffer_height);
		return;
	}

	if (output->frame_callback) {
		wl_callback_destroy(output->frame_callback);
		output->frame_callback = NULL;
	}
	output->frame_callback = wl_surface_frame(output->surface);
	wl_callback_add_listener(output->frame_callback, &frame_listener, output);

	wakeman_log(LOG_TRACE, "Rendering frame for %s (%ux%u, scale %d)",
			output->name ? output->name : "(unnamed)",
			buffer_width, buffer_height, output->scale);

	if (!wakeman_render_video_mpv(output, buffer_width, buffer_height)) {
		wakeman_log(LOG_ERROR, "wakeman_render_output failed for %s (%ux%u, scale %d)",
				output->name ? output->name : "(unnamed)",
				buffer_width, buffer_height, output->scale);
	}
}

static void destroy_wakeman_output(struct wakeman_output *output) {
	if (!output) {
		return;
	}
	wl_list_remove(&output->link);

	if (output->state->egl_initialized) {
		wakeman_egl_destroy_output_surface(output->state, output);
	}

	if (output->layer_surface != NULL) {
		zwlr_layer_surface_v1_destroy(output->layer_surface);
	}
	if (output->surface != NULL) {
		wl_surface_destroy(output->surface);
	}
	zxdg_output_v1_destroy(output->xdg_output);
	wl_output_destroy(output->wl_output);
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

	if (output->state->egl_initialized && !output->egl_window) {
		wakeman_log(LOG_DEBUG, "Creating egl output surface");
		wakeman_egl_create_output_surface(output->state, output);
	} else if (output->egl_window) {
		/* Keep wl_egl_window in sync with size. */
		wakeman_log(LOG_DEBUG, "Resizing egl output surface");
		wl_egl_window_resize(output->egl_window, (int)width, (int)height, 0, 0);
	}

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
	wakeman_log(LOG_TRACE, "handle_global %u (%s v%u)", name, interface, version);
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
}

static const struct wl_callback_listener frame_listener = {
	.done = frame_handle_done,
};


bool wakeman_wayland_connect(struct wakeman_state *state) {
	if (!state) {
		return false;
	}

	state->display = wl_display_connect(NULL);
	if (!state->display) {
		wakeman_log(LOG_ERROR,
		            "Unable to connect to the compositor. "
		            "If your compositor is running, check or set the "
		            "WAYLAND_DISPLAY environment variable.");
		return false;
	}

	struct wl_registry *registry = wl_display_get_registry(state->display);
	wl_registry_add_listener(registry, &registry_listener, state);
	wl_display_roundtrip(state->display);

	if (state->compositor == NULL ||
	    state->shm == NULL ||
	    state->layer_shell == NULL ||
	    state->xdg_output_manager == NULL) {
		wakeman_log(LOG_ERROR, "Missing a required Wayland interface");
		return false;
	}

	return true;
}

bool wakeman_wayland_setup_outputs(struct wakeman_state *state) {
	if (!state || !state->display || !state->xdg_output_manager) {
		return false;
	}

	struct wakeman_output *output;
	wl_list_for_each(output, &state->outputs, link) {
		output->xdg_output = zxdg_output_manager_v1_get_xdg_output(
			state->xdg_output_manager, output->wl_output);
		zxdg_output_v1_add_listener(output->xdg_output,
			&xdg_output_listener, output);
	}

	// This roundtrip will drive xdg_output_* events, which in turn
	// create layer surfaces and EGL surfaces (and eventually call render_frame()).
	wl_display_roundtrip(state->display);
	return true;
}

int wakeman_wayland_get_fd(struct wakeman_state *state) {
	if (!state || !state->display) {
		return -1;
	}
	return wl_display_get_fd(state->display);
}

bool wakeman_wayland_dispatch(struct wakeman_state *state) {
	if (!state || !state->display) {
		return false;
	}
	if (wl_display_dispatch(state->display) == -1) {
		wakeman_log(LOG_ERROR, "Wayland dispatch failed");
		return false;
	}
	return true;
}

void wakeman_wayland_shutdown(struct wakeman_state *state) {
	if (!state) {
		return;
	}

	// Destroy all outputs (this also destroys layer surfaces,
	// wl_surfaces, egl_surfaces, egl_windows, etc.)
	struct wakeman_output *output, *tmp;
	wl_list_for_each_safe(output, tmp, &state->outputs, link) {
		destroy_wakeman_output(output);
	}

	// Tear down global EGL state (context + display)
	if (state->egl_initialized) {
		wakeman_egl_finish(state);
	}

	// Finally disconnect Wayland display if still present
	if (state->display) {
		wl_display_disconnect(state->display);
		state->display = NULL;
	}
}

