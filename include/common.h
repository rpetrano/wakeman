#ifndef _WAKEMAN_COMMON_H
#define _WAKEMAN_COMMON_H
#include <stdbool.h>
#include <wayland-client.h>
#include <cairo/cairo.h>

#define WAKEMAN_DEFAULT_SOCKET_FMT "/run/user/%d/wakeman.sock"

enum background_mode {
	BACKGROUND_MODE_STRETCH,
	BACKGROUND_MODE_FILL,
	BACKGROUND_MODE_FIT,
	BACKGROUND_MODE_CENTER,
	BACKGROUND_MODE_TILE,
	BACKGROUND_MODE_INVALID,
};

enum wakeman_sort_mode {
	WAKEMAN_SORT_MTIME,
	WAKEMAN_SORT_MTIME_DESC,
	WAKEMAN_SORT_CTIME,
	WAKEMAN_SORT_CTIME_DESC,
	WAKEMAN_SORT_NAME,
	WAKEMAN_SORT_NAME_DESC,
	WAKEMAN_SORT_SHUFFLE,
};

void wakeman_get_socket_path(char *buf, size_t buflen);
enum background_mode parse_background_mode(const char *mode);
uint32_t parse_color(const char *color);
bool is_valid_color(const char *color);

enum wakeman_sort_mode parse_sort_mode(const char *s);

#endif
