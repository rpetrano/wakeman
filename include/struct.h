#ifndef _WAKEMAN_STRUCT_H
#define _WAKEMAN_STRUCT_H
#include <wayland-client.h>
#include <cairo/cairo.h>
#include "background-video.h"
#include "common.h"
#include "pool-buffer.h"

struct wakeman_ipc_state {
	struct wl_list configs;  // struct wakeman_ipc_output_config::link
};

enum wakeman_bg_type {
	WAKEMAN_BG_COLOR,
	WAKEMAN_BG_IMAGE,
	WAKEMAN_BG_VIDEO,
};

struct wakeman_ipc_output_config {
	char *output;
	enum wakeman_bg_type type;
	uint32_t color;
	cairo_surface_t *image;
	struct wakeman_video_player *player;
	enum background_mode mode;
	struct wl_list link;
};

struct wakeman_playlist_item {
	char *path;          // full path
	bool is_video;       // true if treated as video
	char *url_path;      // "<path>.url" if exists (optional)
	struct wl_list link; // for state.playlist
};

struct wakeman_state {
	struct wl_display *display;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct zwlr_layer_shell_v1 *layer_shell;
	struct zxdg_output_manager_v1 *xdg_output_manager;
	struct wl_list configs;  // struct wakeman_ipc_output_config::link
	struct wl_list outputs;  // struct wakeman_ipc_output::link
	bool run_display;

	struct wl_list playlist;  // list of wakeman_playlist_item::link
	struct wakeman_playlist_item *current;

	enum wakeman_sort_mode sort_mode;
	char *root_path;          // dir or single file (treated as 1-item listing)
	bool muted;
	uint32_t color;
	enum background_mode mode;

	int ipc_fd;               // Unix socket listener, -1 if disabled
};

struct wakeman_output {
	uint32_t wl_name;
	struct wl_output *wl_output;
	struct zxdg_output_v1 *xdg_output;
	char *name;
	char *identifier;

	struct wakeman_state *state;
	struct wakeman_ipc_output_config *config;

	struct wl_callback *frame_callback;
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer_surface;
	struct pool_buffer buffers[2];
	struct pool_buffer *current_buffer;

	uint32_t width, height;
	int32_t scale;
    uint32_t last_frame_time;

	struct wl_list link;
};

#endif
