#ifndef WAKEMAN_IPC_H
#define WAKEMAN_IPC_H

#include "struct.h"

// Create the listening UNIX socket and return fd, or -1 on error.
int  wakeman_ipc_listen(void);

// Handle a single client on the listening fd (accept + process + close).
void wakeman_ipc_handle_client(int listen_fd, struct wakeman_state *state);

// Reload currently selected media (or color) across outputs.
void wakeman_reload_current_media(struct wakeman_state *state);

#endif /* WAKEMAN_IPC_H */

