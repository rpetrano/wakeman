#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <ctype.h>
#include <getopt.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <errno.h>

#include "log.h"
#include "common.h"

static int send_commands(char **commands, int count, const char *socket_path) {
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		wakeman_log_errno(LOG_ERROR, "socket() failed");
		return -1;
	}

	struct sockaddr_un addr = {0};
	addr.sun_family = AF_UNIX;
	if (strlen(socket_path) >= sizeof(addr.sun_path)) {
		wakeman_log(LOG_ERROR, "Socket path too long: %s", socket_path);
		close(fd);
		return -1;
	}
	strncpy(addr.sun_path, socket_path, sizeof(addr.sun_path) - 1);

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		wakeman_log_errno(LOG_ERROR, "connect(%s) failed", socket_path);
		close(fd);
		return -1;
	}

	for (int i = 0; i < count; ++i) {
		size_t len = strlen(commands[i]);
		if (write(fd, commands[i], len) < 0 ||
		    write(fd, "\n", 1) < 0) {
			wakeman_log_errno(LOG_ERROR, "write() failed");
			close(fd);
			return -1;
		}
		wakeman_log(LOG_IMPORTANCE_LAST, "sent command: %s", commands[i]);
	}

	bool expect_reply = false;
	if (count > 0 && strcmp(commands[count - 1], "STATUS") == 0) {
		expect_reply = true;
	}

	if (expect_reply) {
		wakeman_log(LOG_IMPORTANCE_LAST, "waiting for reply of command: ");
		char buf[4096];
		ssize_t n;
		while ((n = read(fd, buf, sizeof(buf))) > 0) {
			wakeman_log(LOG_IMPORTANCE_LAST, "command reply read %d", (int) n);
			if (fwrite(buf, 1, (size_t)n, stdout) < (size_t)n) {
				wakeman_log(LOG_IMPORTANCE_LAST, "error writing command output");
				break;
			}
		}
	}

	close(fd);
	return 0;
}

char socket_path[108]; // UNIX sun_path limit

static int parse_command_line(int argc, char **argv, char **commands, int commands_len) {
	int cmd_count = 0;

	static struct option long_options[] = {
		{"dir",            required_argument, NULL, 'd'},
		{"sort",           required_argument, NULL, 's'},
		{"color",          required_argument, NULL, 'c'},
		{"mode",           required_argument, NULL, 'm'},
		{"socket",         required_argument, NULL, 'S'},
		{"next",           no_argument,       NULL,  1 },
		{"previous",       no_argument,       NULL,  2 },
		{"open-url",       no_argument,       NULL,  3 },
		{"toggle-mute",    no_argument,       NULL,  4 },
		{"delete-current", no_argument,       NULL,  5 },
		{"shutdown",       no_argument,       NULL,  6 },
		{"status",         no_argument,       NULL,  7 },
		{"next-mode",      no_argument,       NULL,  8 },
		{"help",           no_argument,       NULL, 'h'},
		{0, 0, 0, 0}
	};

	const char *usage =
		"Usage: wakeman-swaybg [options]\n"
		"\n"
		"  -d, --dir PATH          Set root directory or file\n"
		"  -s, --sort MODE         Set sorting (mtime, mtime_desc, ctime, ctime_desc,\n"
		"                          name, name_desc, shuffle)\n"
		"  -c, --color COLOR       Set background color (#rrggbb)\n"
		"  -m, --mode MODE         Set background mode (stretch, fill, fit, center, tile)\n"
		"      --next              Next item\n"
		"      --previous          Previous item\n"
		"      --open-url          Open current item's .url in browser\n"
		"      --toggle-mute       Toggle mute\n"
		"      --delete-current    Delete current item (asks for confirmation)\n"
		"      --shutdown          Shut down the daemon\n"
		"      --status            Print daemon status\n"
        "      --next-mode         Cycle to the next background mode\n"
		"      --socket PATH       Override default IPC socket path\n"
		"  -h, --help              Show this help\n";

	int opt;
	while ((opt = getopt_long(argc, argv, "d:s:c:m:S:h", long_options, NULL)) != -1) {
		switch (opt) {
		case 'd': { // SET_DIR
			size_t len = strlen(optarg) + 8;
			char *cmd = malloc(len);
			snprintf(cmd, len, "SET_DIR %s", optarg);
			commands[cmd_count++] = cmd;
			break;
		}
		case 's': { // SET_SORT
			size_t len = strlen(optarg) + 10;
			char *cmd = malloc(len);
			snprintf(cmd, len, "SET_SORT %s", optarg);
			commands[cmd_count++] = cmd;
			break;
		}
		case 'c': { // SET_COLOR
			// optionally validate with is_valid_color(optarg)
			size_t len = strlen(optarg) + 11;
			char *cmd = malloc(len);
			snprintf(cmd, len, "SET_COLOR %s", optarg);
			commands[cmd_count++] = cmd;
			break;
		}
		case 'm': { // SET_MODE
			size_t len = strlen(optarg) + 10;
			char *cmd = malloc(len);
			snprintf(cmd, len, "SET_MODE %s", optarg);
			commands[cmd_count++] = cmd;
			break;
		}
		case 'S': { // override socket path
			strncpy(socket_path, optarg, sizeof(socket_path) - 1);
			socket_path[sizeof(socket_path) - 1] = '\0';
			break;
		}
		case 1: { // --next
			commands[cmd_count++] = strdup("NEXT");
			break;
		}
		case 2: { // --previous
			commands[cmd_count++] = strdup("PREVIOUS");
			break;
		}
		case 3: { // --open-url
			commands[cmd_count++] = strdup("OPEN_URL");
			break;
		}
		case 4: { // --toggle-mute
			commands[cmd_count++] = strdup("TOGGLE_MUTE");
			break;
		}
		case 5: { // --delete-current
			commands[cmd_count++] = strdup("DELETE_CURRENT");
			break;
		}
		case 6: { // --shutdown
			commands[cmd_count++] = strdup("SHUTDOWN");
			break;
		}
		case 7: { // --status
			commands[cmd_count++] = strdup("STATUS");
			break;
		}
		case 8: { // --next-mode
			commands[cmd_count++] = strdup("NEXT_MODE");
			break;
		}
		case 'h':
		default:
			fprintf(opt == 'h' ? stdout : stderr, "%s", usage);
			// free any allocated commands
			for (int i = 0; i < cmd_count; ++i) {
				free(commands[i]);
			}
			return opt == 'h' ? -1 : 0;
		}

		if (cmd_count >= commands_len) {
			wakeman_log(LOG_ERROR, "Too many commands in one invocation");
			break;
		}
	}

	if (cmd_count == 0) {
		fprintf(stderr, "%s", usage);
		return -1;
	}

	return cmd_count;
}

int main(int argc, char **argv) {
	wakeman_log_init(LOG_DEBUG);

	wakeman_get_socket_path(socket_path, sizeof(socket_path));

	char *commands[64];
	int cmd_count = parse_command_line(argc, argv, commands, 64);
	if (cmd_count < 0) {
		return EXIT_FAILURE;
	}

	int ret = send_commands(commands, cmd_count, socket_path);

	for (int i = 0; i < cmd_count; ++i) {
		free(commands[i]);
	}

	return (ret == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}

