#ifndef WAKEMAN_PLAYLIST_H
#define WAKEMAN_PLAYLIST_H

#include "struct.h"

int wakeman_is_supported_file(const char *path);
void wakeman_clear_playlist(struct wakeman_state *state);
void wakeman_scan_dir(struct wakeman_state *state, const char *dirpath);
void wakeman_build_playlist(struct wakeman_state *state);

#endif
