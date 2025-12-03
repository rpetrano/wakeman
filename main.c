#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <ctype.h>
#include <getopt.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wayland-client.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>

#include "log.h"
#include "ipc.h"
#include "struct.h"
#include "playlist.h"
#include "wayland.h"
#include "mpv-backend.h"
#include "egl-backend.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

static volatile sig_atomic_t g_terminate = 0;

static void wakeman_handle_signal(int signo) {
	(void)signo;
	g_terminate = 1;
}

static void wakeman_free_configs(struct wakeman_state *state) {
	if (!state) {
		return;
	}
	struct wakeman_ipc_output_config *cfg, *tmp;
	wl_list_for_each_safe(cfg, tmp, &state->configs, link) {
		wl_list_remove(&cfg->link);
		free(cfg->output);
		free(cfg);
	}
}

static void wakeman_print_usage(const char *progname) {
	fprintf(stderr,
		"Usage: %s [options]\n"
		"\n"
		"  -d, --dir PATH      Set root directory or file\n"
		"  -s, --sort MODE     Set sorting (mtime, mtime_desc, ctime,\n"
		"                      ctime_desc, name, name_desc, shuffle)\n"
		"  -c, --color COLOR   Set background color (#rrggbb)\n"
		"  -m, --mode MODE     Set background mode (stretch, fill, fit,\n"
		"                      center, tile)\n"
		"  -M, --mute          Start muted\n"
		"  -h, --help          Show this help\n",
		progname);
}

static int wakeman_parse_daemon_args(int argc, char **argv,
		struct wakeman_state *state) {

	static struct option long_opts[] = {
		{"dir",   required_argument, NULL, 'd'},
		{"sort",  required_argument, NULL, 's'},
		{"color", required_argument, NULL, 'c'},
		{"mode",  required_argument, NULL, 'm'},
		{"mute",  no_argument,       NULL, 'M'},
		{"help",  no_argument,       NULL, 'h'},
		{0, 0, 0, 0}
	};

	int c;
	while ((c = getopt_long(argc, argv, "d:s:c:m:Mh", long_opts, NULL)) != -1) {
		switch (c) {
		case 'd':
			free(state->root_path);
			state->root_path = strdup(optarg);
			return 0;
		case 's':
			state->sort_mode = parse_sort_mode(optarg);
			return 0;
		case 'c':
			state->color = parse_color(optarg);
			return 0;
		case 'm':
			state->mode = parse_background_mode(optarg);
			return 0;
		case 'M':
			state->muted = true;
			return 0;
		case 'h':
		default:
			wakeman_print_usage(argv[0]);
			return c == 'h' ? 0 : -1;
		}
	}
	return 0;
}

int main(int argc, char **argv) {
	srand((unsigned)time(NULL));
	wakeman_log_init(LOG_DEBUG);

	struct wakeman_state state = {0};
	state.mpv_render_initialized = false;
	wl_list_init(&state.configs);
	wl_list_init(&state.outputs);
	wl_list_init(&state.playlist);

	state.mode = BACKGROUND_MODE_FIT; // sane defaults
	state.color = 0x000000FF;
	state.sort_mode = WAKEMAN_SORT_SHUFFLE;
	state.muted = true;
	state.ipc_fd = wakeman_ipc_listen();

	if (wakeman_parse_daemon_args(argc, argv, &state) < 0)
		return EXIT_FAILURE;

	struct sigaction sa = {0};
	sa.sa_handler = wakeman_handle_signal;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	if (sigaction(SIGINT, &sa, NULL) < 0 ||
			sigaction(SIGTERM, &sa, NULL) < 0) {
		wakeman_log_errno(LOG_ERROR, "sigaction failed");
		/* Not fatal; continue without signal handling. */
	}

	wakeman_build_playlist(&state);

	// create global config "*"
	struct wakeman_ipc_output_config *cfg =
		calloc(1, sizeof(*cfg));
	if (!cfg) {
		wakeman_log(LOG_ERROR, "Out of memory creating global config");
		return 1;
	}
	cfg->output = strdup("*");
	cfg->type   = WAKEMAN_BG_COLOR;
	cfg->color  = state.color;
	cfg->mode   = state.mode;
	wl_list_insert(&state.configs, &cfg->link);

	// This will just set type/color initially; mpv is still NULL here -> safe.
	wakeman_reload_current_media(&state);

	// Wayland + EGL + mpv setup
	if (!wakeman_wayland_connect(&state)) {
		return 1;
	}

	if (!wakeman_egl_init(&state)) {
		wakeman_log(LOG_ERROR, "EGL init failed; continuing without GPU rendering");
		//return 1;
	}

	state.mpv = wakeman_mpv_create(&state);
	if (!state.mpv) {
		wakeman_log(LOG_ERROR, "Failed to initialize mpv backend.");
		wakeman_wayland_shutdown(&state);
		return 1;
	}

	wakeman_mpv_set_muted(state.mpv, state.muted);
	wakeman_mpv_set_mode(state.mpv, state.mode);

	if (!wakeman_wayland_setup_outputs(&state)) {
		wakeman_log(LOG_ERROR, "Failed to set up Wayland outputs");
		wakeman_mpv_destroy(state.mpv);
		wakeman_wayland_shutdown(&state);
		return 1;
	}

	int wl_fd = wakeman_wayland_get_fd(&state);

	state.run_display = true;
	wl_display_roundtrip(state.display);

	while (state.run_display) {
		if (g_terminate) {
			wakeman_log(LOG_INFO, "Terminating on signal");
			break;
		}

		struct pollfd fds[2];

		int nfds = 0;
		int wl_index  = -1;
		int ipc_index = -1;

		wl_index = nfds;
		fds[nfds].fd = wl_fd;
		fds[nfds].events = POLLIN;
		nfds++;

		if (state.ipc_fd >= 0) {
			ipc_index = nfds;
			fds[nfds].fd = state.ipc_fd;
			fds[nfds].events = POLLIN;
			nfds++;
		}

		int ret = poll(fds, nfds, -1);
		if (ret < 0) {
			if (errno == EINTR) {
				continue;
			}
			wakeman_log_errno(LOG_ERROR, "poll() failed");
			break;
		}

		// Wayland events
		if (wl_index >= 0 && (fds[wl_index].revents & POLLIN)) {
			if (!wakeman_wayland_dispatch(&state)) {
				break;
			}
		}

		// IPC events
		if (ipc_index >= 0 && (fds[ipc_index].revents & POLLIN)) {
			wakeman_log(LOG_TRACE, "Received IPC activity");
			wakeman_ipc_handle_client(state.ipc_fd, &state);
		}
	}

	if (state.mpv) {
		wakeman_mpv_destroy(state.mpv);
		state.mpv = NULL;
	}

	wakeman_wayland_shutdown(&state);

	if (state.ipc_fd >= 0) {
		close(state.ipc_fd);
		state.ipc_fd = -1;
	}

	wakeman_clear_playlist(&state);
	free(state.root_path);
	state.root_path = NULL;
	wakeman_free_configs(&state);

	return 0;
}

