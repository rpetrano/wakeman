#ifndef WAKEMAN_EGL_BACKEND_H
#define WAKEMAN_EGL_BACKEND_H

#include <stdbool.h>

#include "struct.h"

/* Initialize global EGL display+context based on state->display. */
bool wakeman_egl_init(struct wakeman_state *state);
void wakeman_egl_finish(struct wakeman_state *state);

/* Create/destroy per-output wl_egl_window + EGLSurface. */
bool wakeman_egl_create_output_surface(struct wakeman_state *state, struct wakeman_output *output);
void wakeman_egl_destroy_output_surface(struct wakeman_state *state, struct wakeman_output *output);

#endif

