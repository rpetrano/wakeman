#ifndef WAKEMAN_MPV_BACKEND_H
#define WAKEMAN_MPV_BACKEND_H

#include <stdbool.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include "struct.h"

struct wakeman_mpv_backend {
	mpv_handle *mpv;
	mpv_render_context *render_ctx;
};

struct wakeman_mpv_backend * wakeman_mpv_create(struct wakeman_state *state);

void wakeman_mpv_destroy(struct wakeman_mpv_backend *backend);

bool wakeman_mpv_load_file(struct wakeman_mpv_backend *backend, const char *path);

void wakeman_mpv_set_mode(struct wakeman_mpv_backend *backend, int background_mode);

void wakeman_mpv_set_muted(struct wakeman_mpv_backend *backend, bool muted);

void wakeman_mpv_stop(struct wakeman_mpv_backend *backend);

bool wakeman_mpv_init_render(struct wakeman_mpv_backend *backend);

bool wakeman_mpv_render_frame(struct wakeman_state *state, int fb_width, int fb_height);

bool wakeman_render_video_mpv(struct wakeman_output *output, int buffer_width, int buffer_height);

void wakeman_mpv_set_background(struct wakeman_mpv_backend *backend, uint32_t color);

#endif /* WAKEMAN_MPV_BACKEND_H */

