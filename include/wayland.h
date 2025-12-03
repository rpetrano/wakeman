#ifndef _WAKEMAN_WAYLAND_H
#define _WAKEMAN_WAYLAND_H

// One-time connection + registry + interface discovery.
bool wakeman_wayland_connect(struct wakeman_state *state);

// Called after EGL + mpv are initialized.
// Hooks xdg_output listeners and does a roundtrip
// that will create layer surfaces + EGL surfaces.
bool wakeman_wayland_setup_outputs(struct wakeman_state *state);

// Get Wayland fd for poll().
int wakeman_wayland_get_fd(struct wakeman_state *state);

// Dispatch Wayland events once. Returns false on fatal error.
bool wakeman_wayland_dispatch(struct wakeman_state *state);

// Destroy outputs, EGL surfaces and disconnect from display.
void wakeman_wayland_shutdown(struct wakeman_state *state);

void render_frame(struct wakeman_output *output);

#endif /* WAKEMAN_WAYLAND_H */

