#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <mpv/client.h>
#include <mpv/render_gl.h>

#include "log.h"
#include "common.h"
#include "mpv-backend.h"

struct wakeman_mpv_backend *wakeman_mpv_create(struct wakeman_state *state) {
	(void)state; // unused for now

	mpv_handle *mpv = mpv_create();
	if (!mpv) {
		wakeman_log(LOG_ERROR, "mpv_create() failed");
		return NULL;
	}

	if (mpv_set_option_string(mpv, "config", "no") < 0) {
		wakeman_log(LOG_ERROR, "Failed to set mpv option config=gpu");
		mpv_terminate_destroy(mpv);
		return NULL;
	}

	if (mpv_set_option_string(mpv, "force-window", "no") < 0) {
		wakeman_log(LOG_ERROR, "Failed to set mpv option vo=gpu");
		mpv_terminate_destroy(mpv);
		return NULL;
	}

	if (mpv_set_option_string(mpv, "vo", "libmpv") < 0) {
		wakeman_log(LOG_ERROR, "Failed to set mpv option vo=libmpv");
		mpv_terminate_destroy(mpv);
		return NULL;
	}

	/* Reduce noise a bit. Adjust to taste. */
	if (mpv_set_option_string(mpv, "msg-level", "all=no,libmpv=warn") < 0) {
		wakeman_log(LOG_DEBUG, "Failed to set mpv msg-level (non-fatal)");
	}

	if (mpv_set_option_string(mpv, "loop-file", "inf") < 0) {
		wakeman_log(LOG_DEBUG, "Failed to set mpv option loop-file=inf");
	}

	if (mpv_initialize(mpv) < 0) {
		wakeman_log(LOG_ERROR, "mpv_initialize() failed");
		mpv_terminate_destroy(mpv);
		return NULL;
	}

	struct wakeman_mpv_backend *backend = calloc(1, sizeof(*backend));
	if (!backend) {
		wakeman_log(LOG_ERROR, "Out of memory creating mpv backend");
		mpv_terminate_destroy(mpv);
		return NULL;
	}

	backend->mpv = mpv;
	wakeman_mpv_set_background(backend, state->color);

	wakeman_log(LOG_INFO, "libmpv backend initialized");
	return backend;
}

void wakeman_mpv_destroy(struct wakeman_mpv_backend *backend) {
	if (!backend) {
		return;
	}
	if (backend->render_ctx) {
		mpv_render_context_free(backend->render_ctx);
		backend->render_ctx = NULL;
	}
	if (backend->mpv) {
		mpv_terminate_destroy(backend->mpv);
		backend->mpv = NULL;
	}
	free(backend);
}

bool wakeman_mpv_load_file(struct wakeman_mpv_backend *backend, const char *path) {
	if (!backend || !backend->mpv || !path) {
		return false;
	}

	wakeman_log(LOG_INFO, "mpv-backend: loading file '%s'", path);

	const char *cmd[] = { "loadfile", path, "replace", NULL };
	int r = mpv_command(backend->mpv, cmd);
	if (r < 0) {
		wakeman_log(LOG_ERROR, "mpv loadfile failed for '%s' (err=%d)", path, r);
		return false;
	}
	return true;
}


void wakeman_mpv_set_mode(struct wakeman_mpv_backend *backend, int background_mode) {
	if (!backend || !backend->mpv) {
		return;
	}

	const char *keepaspect = "yes";
	const char *video_unscaled = "no";
	double panscan = 0.0;

	switch (background_mode) {
	case BACKGROUND_MODE_STRETCH:
		// Fill entire window, ignore aspect.
		keepaspect = "no";
		video_unscaled = "no";
		panscan = 0.0;
		break;

	case BACKGROUND_MODE_FILL:
		// Aspect-correct fill with cropping.
		keepaspect = "yes";
		video_unscaled = "no";
		panscan = 1.0;   // zoom to fill, crop overflow
		break;

	case BACKGROUND_MODE_CENTER:
		// No scaling, centered. Larger video is cropped.
		keepaspect = "yes";
		video_unscaled = "yes";
		panscan = 0.0;
		break;

	case BACKGROUND_MODE_FIT:
		// Aspect-correct fit (no cropping, letterbox/pillarbox).
	case BACKGROUND_MODE_TILE:
	default:
		keepaspect = "yes";
		video_unscaled = "no";
		panscan = 0.0;
		break;
	}

	if (mpv_set_property_string(backend->mpv, "keepaspect", keepaspect) < 0) {
		wakeman_log(LOG_DEBUG, "mpv: failed to set keepaspect=%s", keepaspect);
	}
	if (mpv_set_property_string(backend->mpv, "video-unscaled", video_unscaled) < 0) {
		wakeman_log(LOG_DEBUG, "mpv: failed to set video-unscaled=%s", video_unscaled);
	}
	if (mpv_set_property(backend->mpv, "panscan", MPV_FORMAT_DOUBLE, &panscan) < 0) {
		wakeman_log(LOG_DEBUG, "mpv: failed to set panscan=%lf", panscan);
	}
}

void wakeman_mpv_set_muted(struct wakeman_mpv_backend *backend, bool muted) {
	if (!backend || !backend->mpv) {
		return;
	}
	const char *val = muted ? "yes" : "no";
	if (mpv_set_option_string(backend->mpv, "mute", val) < 0) {
		wakeman_log(LOG_ERROR, "Failed to set mpv mute=%s", val);
	} else {
		wakeman_log(LOG_INFO, "mpv mute=%s", val);
	}
}

void wakeman_mpv_stop(struct wakeman_mpv_backend *backend) {
	if (!backend || !backend->mpv) return;
	const char *cmd[] = { "stop", NULL };
	int r = mpv_command(backend->mpv, cmd);
	if (r < 0) {
		wakeman_log(LOG_DEBUG, "mpv stop failed (err=%d)", r);
	}
}

static void *wakeman_mpv_get_proc_address(void *ctx, const char *name) {
	(void)ctx;
	return (void *)eglGetProcAddress(name);
}

bool wakeman_mpv_init_render(struct wakeman_mpv_backend *backend) {
	if (!backend || !backend->mpv) {
		return false;
	}
	if (backend->render_ctx) {
		return true; // already initialized
	}

	mpv_opengl_init_params gl_init = {
		.get_proc_address = wakeman_mpv_get_proc_address,
		.get_proc_address_ctx = NULL,
	};

	const char *api_type = MPV_RENDER_API_TYPE_OPENGL;

	mpv_render_param params[] = {
		{ MPV_RENDER_PARAM_API_TYPE,           (void *)api_type },
		{ MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl_init },
		{ 0 }
	};

	int r = mpv_render_context_create(&backend->render_ctx,
			backend->mpv,
			params);
	if (r < 0) {
		wakeman_log(LOG_ERROR,
				"mpv_render_context_create failed: %d (%s)",
				r, mpv_error_string(r));
		return false;
	}

	wakeman_log(LOG_INFO, "mpv render context initialized");
	return true;
}

bool wakeman_mpv_render_frame(struct wakeman_state *state, int vp_width, int vp_height) {
	struct wakeman_mpv_backend *backend = state->mpv;

	if (!backend || !backend->render_ctx) {
		return false;
	}

	// For now we just clear and let mpv render full surface.
	glViewport(0, 0, vp_width, vp_height);
	glClear(GL_COLOR_BUFFER_BIT);

	mpv_render_param params[] = {
		{
			.type = MPV_RENDER_PARAM_OPENGL_FBO,
			.data = &(mpv_opengl_fbo){
				.fbo = 0,               // default framebuffer
				.w   = vp_width,
				.h   = vp_height,
				.internal_format = 0,   // let mpv pick
			},
		},
		{
			.type = MPV_RENDER_PARAM_FLIP_Y,
			.data = &(int){1},         // Wayland/EGL usually needs Y-flip
		},
		{ 0 },
	};

	mpv_event *ev;
	while ((ev = mpv_wait_event(backend->mpv, 0))->event_id != MPV_EVENT_NONE) {
		if (ev->event_id == MPV_EVENT_FILE_LOADED ||
			ev->event_id == MPV_EVENT_VIDEO_RECONFIG)
		{
			wakeman_mpv_set_mode(backend, state->mode);
			wakeman_mpv_set_background(backend, state->color);
		}
	}

	int r = mpv_render_context_render(backend->render_ctx, params);
	if (r < 0) {
		wakeman_log(LOG_ERROR, "mpv_render_context_render failed: %d (%s)",
				r, mpv_error_string(r));
		return false;
	}

	return true;
}

bool wakeman_render_video_mpv(struct wakeman_output *output, int buffer_width, int buffer_height) {
	struct wakeman_state *state = output->state;

	if (!state->egl_initialized || output->egl_surface == EGL_NO_SURFACE) {
		wakeman_log(LOG_ERROR,
				"Skipping render for %s: EGL uninitialized or no surface available",
				output->name ? output->name : "(unnamed)");
		return false;
	}

	if (!state->mpv_render_initialized) {
		wakeman_log(LOG_ERROR,
				"Skipping render for %s: MPV uninitialized",
				output->name ? output->name : "(unnamed)");
		return false;
	}

	if (!eglMakeCurrent(state->egl_display,
				output->egl_surface,
				output->egl_surface,
				state->egl_context)) {
		wakeman_log(LOG_ERROR, "eglMakeCurrent failed in video render");
		return false;
	}

	// Background color (match your color config)
	struct wakeman_ipc_output_config *cfg = output->config;
	uint32_t col = cfg ? cfg->color : state->color;
	float r = ((col >> 24) & 0xFF) / 255.0f;
	float g = ((col >> 16) & 0xFF) / 255.0f;
	float b = ((col >>  8) & 0xFF) / 255.0f;
	float a = ((col >>  0) & 0xFF) / 255.0f;

	glViewport(0, 0, buffer_width, buffer_height);
	glClearColor(r, g, b, a);
	glClear(GL_COLOR_BUFFER_BIT);

	struct wakeman_playlist_item *item = state->current;
	if (item) {
		// Make sure mpv processes its internal update queue
		if (state->mpv->render_ctx) {
			mpv_render_context_update(state->mpv->render_ctx);
		}

		if (!wakeman_mpv_render_frame(state,
					buffer_width, buffer_height)) {
			wakeman_log(LOG_ERROR,
					"mpv GL render failed for %s",
					output->name ? output->name : "(unnamed)");
			// fall through: we still have the clear color
		}
	}

	eglSwapBuffers(state->egl_display, output->egl_surface);

	// wl_surface_commit is done via EGL/wl_egl_window on swap
	if (wl_display_flush(state->display) < 0) {
		wakeman_log_errno(LOG_ERROR, "wl_display_flush failed (render)");
	}

	return true;
}

void wakeman_mpv_set_background(struct wakeman_mpv_backend *backend, uint32_t color) {
	if (!backend || !backend->mpv)
		return;

	float r = ((color >> 24) & 0xFF) / 255.0f;
	float g = ((color >> 16) & 0xFF) / 255.0f;
	float b = ((color >>  8) & 0xFF) / 255.0f;
	float a = ((color >>  0) & 0xFF) / 255.0f;

	char buf[64];
	snprintf(buf, sizeof(buf), "%f/%f/%f/%f", r, g, b, a);

	int rc = mpv_set_property_string(backend->mpv, "background-color", buf);
	if (rc < 0) {
		wakeman_log(LOG_ERROR, "Failed to set mpv background-color='%s' (%s)",
				buf, mpv_error_string(rc));
	}
}

