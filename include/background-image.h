#ifndef _WAKEMAN_BACKGROUND_IMAGE_H
#define _WAKEMAN_BACKGROUND_IMAGE_H
#include "struct.h"
#include "cairo.h"

cairo_surface_t *load_background_image(const char *path);
void render_background_image(cairo_t *cairo, cairo_surface_t *image,
		enum background_mode mode, int buffer_width, int buffer_height);

#endif
