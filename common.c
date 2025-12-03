#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "common.h"
#include "log.h"

void wakeman_get_socket_path(char *buf, size_t buflen) {
	snprintf(buf, buflen, WAKEMAN_DEFAULT_SOCKET_FMT, getuid());
}

enum background_mode parse_background_mode(const char *mode) {
	if (strcmp(mode, "stretch") == 0) {
		return BACKGROUND_MODE_STRETCH;
	} else if (strcmp(mode, "fill") == 0) {
		return BACKGROUND_MODE_FILL;
	} else if (strcmp(mode, "fit") == 0) {
		return BACKGROUND_MODE_FIT;
	} else if (strcmp(mode, "center") == 0) {
		return BACKGROUND_MODE_CENTER;
	} else if (strcmp(mode, "tile") == 0) {
		return BACKGROUND_MODE_TILE;
	}
	wakeman_log(LOG_ERROR, "Unsupported background mode: %s", mode);
	return BACKGROUND_MODE_INVALID;
}

uint32_t parse_color(const char *color) {
	if (color[0] == '#') {
		++color;
	}

	int len = strlen(color);
	if (len != 6 && len != 8) {
		wakeman_log(LOG_DEBUG, "Invalid color %s, defaulting to 0xFFFFFFFF",
				color);
		return 0xFFFFFFFF;
	}
	uint32_t res = (uint32_t)strtoul(color, NULL, 16);
	if (strlen(color) == 6) {
		res = (res << 8) | 0xFF;
	}
	return res;
}

bool is_valid_color(const char *color) {
	int len = strlen(color);
	if (len != 7 || color[0] != '#') {
		wakeman_log(LOG_ERROR, "%s is not a valid color for wakeman. "
				"Color should be specified as #rrggbb (no alpha).", color);
		return false;
	}

	int i;
	for (i = 1; i < len; ++i) {
		if (!isxdigit(color[i])) {
			return false;
		}
	}

	return true;
}

enum wakeman_sort_mode parse_sort_mode(const char *s) {
	if (strcmp(s, "mtime") == 0)        return WAKEMAN_SORT_MTIME;
	if (strcmp(s, "mtime_desc") == 0)   return WAKEMAN_SORT_MTIME_DESC;
	if (strcmp(s, "ctime") == 0)        return WAKEMAN_SORT_CTIME;
	if (strcmp(s, "ctime_desc") == 0)   return WAKEMAN_SORT_CTIME_DESC;
	if (strcmp(s, "name") == 0)         return WAKEMAN_SORT_NAME;
	if (strcmp(s, "name_desc") == 0)    return WAKEMAN_SORT_NAME_DESC;
	if (strcmp(s, "shuffle") == 0)      return WAKEMAN_SORT_SHUFFLE;

	wakeman_log(LOG_ERROR, "Unknown sort mode '%s', using mtime", s);
	return WAKEMAN_SORT_MTIME;
}

