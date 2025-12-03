#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <stdio.h>

#include <EGL/egl.h>
#include <wayland-egl.h>

#include "log.h"
#include "struct.h"
#include "egl-backend.h"
#include "mpv-backend.h"

bool wakeman_egl_init(struct wakeman_state *state) {
	if (!state || !state->display) {
		wakeman_log(LOG_ERROR, "wakeman_egl_init: state/display not ready");
		return false;
	}

	state->egl_display = eglGetDisplay((EGLNativeDisplayType)state->display);
	if (state->egl_display == EGL_NO_DISPLAY) {
		wakeman_log(LOG_ERROR, "eglGetDisplay failed");
		return false;
	}

	EGLint major = 0, minor = 0;
	if (!eglInitialize(state->egl_display, &major, &minor)) {
		wakeman_log(LOG_ERROR, "eglInitialize failed");
		return false;
	}
	wakeman_log(LOG_INFO, "EGL initialized: %d.%d", major, minor);

	if (!eglBindAPI(EGL_OPENGL_ES_API)) {
		wakeman_log(LOG_ERROR, "eglBindAPI(EGL_OPENGL_ES_API) failed");
		return false;
	}

	static const EGLint cfg_attribs[] = {
		EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE,        8,
		EGL_GREEN_SIZE,      8,
		EGL_BLUE_SIZE,       8,
		EGL_ALPHA_SIZE,      8,
		EGL_NONE
	};

	EGLConfig cfg = NULL;
	EGLint ncfg = 0;
	if (!eglChooseConfig(state->egl_display, cfg_attribs, &cfg, 1, &ncfg) || ncfg < 1) {
		wakeman_log(LOG_ERROR, "eglChooseConfig failed");
		return false;
	}

	state->egl_config = cfg;

	static const EGLint ctx_attribs[] = {
		EGL_CONTEXT_CLIENT_VERSION, 2,
		EGL_NONE
	};

	state->egl_context = eglCreateContext(state->egl_display, cfg,
			EGL_NO_CONTEXT, ctx_attribs);
	if (state->egl_context == EGL_NO_CONTEXT) {
		wakeman_log(LOG_ERROR, "eglCreateContext failed");
		return false;
	}

	state->egl_initialized = true;
	wakeman_log(LOG_INFO, "EGL context created");
	return true;
}

void wakeman_egl_finish(struct wakeman_state *state) {
	if (!state || !state->egl_display) {
		return;
	}

	if (state->egl_context != EGL_NO_CONTEXT) {
		eglDestroyContext(state->egl_display, state->egl_context);
		state->egl_context = EGL_NO_CONTEXT;
	}

	eglTerminate(state->egl_display);
	state->egl_display = EGL_NO_DISPLAY;
	state->egl_initialized = false;
}

bool wakeman_egl_create_output_surface(struct wakeman_state *state, struct wakeman_output *output) {
	if (!state || !output) {
		return false;
	}
	if (!state->egl_initialized) {
		return false;
	}
	if (output->egl_window || output->egl_surface != EGL_NO_SURFACE) {
		return true; // already created
	}

	int w = (int)(output->width ? output->width : 1);
	int h = (int)(output->height ? output->height : 1);

	output->egl_window = wl_egl_window_create(output->surface, w, h);
	if (!output->egl_window) {
		wakeman_log(LOG_ERROR, "wl_egl_window_create failed for output %s",
				output->name ? output->name : "(unnamed)");
		return false;
	}

	output->egl_surface = eglCreateWindowSurface(
			state->egl_display,
			state->egl_config,
			(EGLNativeWindowType)output->egl_window,
			NULL
			);

	if (output->egl_surface == EGL_NO_SURFACE) {
		wakeman_log(LOG_ERROR, "eglCreateWindowSurface failed");
		wl_egl_window_destroy(output->egl_window);
		output->egl_window = NULL;
		return false;
	}

	if (!eglMakeCurrent(state->egl_display,
				output->egl_surface,
				output->egl_surface,
				state->egl_context)) {
		wakeman_log(LOG_ERROR, "eglMakeCurrent failed for output %s",
				output->name ? output->name : "(unnamed)");
			return false;
	}

	wakeman_log(LOG_INFO, "EGL surface created for output %s (%ux%u)",
			output->name ? output->name : "(unnamed)",
			output->width, output->height);

	if (!state->mpv_render_initialized && state->mpv) {
		if (!wakeman_mpv_init_render(state->mpv)) {
			wakeman_log(LOG_ERROR, "Failed to init mpv render context");
		} else {
			state->mpv_render_initialized = true;
		}
	}

	return true;
}

void wakeman_egl_destroy_output_surface(struct wakeman_state *state, struct wakeman_output *output) {
	if (!state || !output) {
		return;
	}

	if (output->egl_surface != EGL_NO_SURFACE) {
		eglDestroySurface(state->egl_display, output->egl_surface);
		output->egl_surface = EGL_NO_SURFACE;
	}
	if (output->egl_window) {
		wl_egl_window_destroy(output->egl_window);
		output->egl_window = NULL;
	}
}

