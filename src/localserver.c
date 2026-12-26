/*
	Copyright (c) 2026 KyroSpades contributors

	This file is part of KyroSpades.

	KyroSpades is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	KyroSpades is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with KyroSpades.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "localserver.h"

#ifndef KS_LOCAL_SERVER

/* a build without the server: nothing to start */
bool localserver_available(void) { return false; }
bool localserver_start(const struct localserver_options* o) { (void)o; return false; }
enum localserver_state localserver_poll(void) { return LOCALSERVER_STOPPED; }
void localserver_stop(void) { }
bool localserver_running(void) { return false; }
int localserver_port(void) { return 0; }
const char* localserver_code(void) { return ""; }
const char* localserver_next_code(void) { return ""; }
void localserver_forget_code(void) { }
const char* localserver_error(void) { return "This build has no local server"; }

#else

#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <ngnet/p2p.h>

#include "file.h"
#include "log.h"

#define LS_FIRST_PORT 32887
#define LS_PORT_TRIES 100
#define LS_START_TIMEOUT 90.0 /* a map not installed is downloaded first */
#define LS_LOG "logs/ngspades-server.log"

static pid_t ls_pid = 0;
static enum localserver_state ls_state = LOCALSERVER_STOPPED;
static int ls_port = 0;
static char ls_code[16] = "";
static char ls_error[256] = "";
static char ls_root[1024] = "";
static char ls_binary[1100] = "";
static double ls_started_at = 0.0;
static bool ls_atexit_set = false;

static double ls_now(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void ls_fail(const char* why) {
	snprintf(ls_error, sizeof ls_error, "%s", why);
	ls_state = LOCALSERVER_FAILED;
	log_error("Local server: %s", why);
}

/* the folder the running client was started from, without SDL: the game also
   builds against GLFW, where SDL.h is not even on the include path */
static void ls_executable_dir(char* out, size_t out_size) {
	out[0] = 0;
#ifdef __APPLE__
	uint32_t size = (uint32_t)out_size;
	if(_NSGetExecutablePath(out, &size) != 0)
		out[0] = 0;
#elif defined(__linux__)
	ssize_t length = readlink("/proc/self/exe", out, out_size - 1);
	if(length > 0)
		out[length] = 0;
	else
		out[0] = 0;
#endif
	if(!out[0])
		return;
	char* slash = strrchr(out, '/');
	if(slash)
		*slash = 0;
	else
		out[0] = 0;
}

/* the server folder: <dir>/server/ngspades-server with its Resources/ beside it */
static bool ls_find(void) {
	char candidates[2][1024];
	int count = 0;
	snprintf(candidates[count++], sizeof candidates[0], "server");
	char exe_dir[1024];
	ls_executable_dir(exe_dir, sizeof exe_dir);
	if(exe_dir[0])
		snprintf(candidates[count++], sizeof candidates[0], "%s/server", exe_dir);
	for(int i = 0; i < count; i++) {
		char binary[1100];
		snprintf(binary, sizeof binary, "%s/ngspades-server", candidates[i]);
		if(access(binary, X_OK) == 0) {
			char* real = realpath(candidates[i], NULL);
			if(!real)
				continue;
			snprintf(ls_root, sizeof ls_root, "%s", real);
			snprintf(ls_binary, sizeof ls_binary, "%s/ngspades-server", real);
			free(real);
			return true;
		}
	}
	return false;
}

bool localserver_available(void) {
	return ls_pid != 0 || ls_find();
}

static bool ls_port_free(int port) {
	for(int p = port; p <= port + 1; p++) { /* the game's port and the WebRTC one after it */
		int fd = socket(AF_INET, SOCK_DGRAM, 0);
		if(fd < 0)
			return false;
		struct sockaddr_in addr;
		memset(&addr, 0, sizeof addr);
		addr.sin_family = AF_INET;
		addr.sin_port = htons((uint16_t)p);
		addr.sin_addr.s_addr = htonl(INADDR_ANY);
		int ok = bind(fd, (struct sockaddr*)&addr, sizeof addr) == 0;
		close(fd);
		if(!ok)
			return false;
	}
	return true;
}

static void ls_atexit(void) {
	localserver_stop();
}

bool localserver_start(const struct localserver_options* options) {
	char keep[sizeof ls_code];
	snprintf(keep, sizeof keep, "%s", ls_code); /* the code the setup screen showed */
	localserver_stop();
	snprintf(ls_code, sizeof ls_code, "%s", keep);
	ls_state = LOCALSERVER_STOPPED;
	ls_error[0] = 0;
	if(!options || !options->friends)
		ls_code[0] = 0;
	if(!ls_find()) {
		ls_fail("The ngspades server is not installed next to the game");
		return false;
	}
	ls_port = 0;
	for(int i = 0; i < LS_PORT_TRIES; i += 2) {
		if(ls_port_free(LS_FIRST_PORT + i)) {
			ls_port = LS_FIRST_PORT + i;
			break;
		}
	}
	if(!ls_port) {
		ls_fail("No free port for the local server");
		return false;
	}
	if(!file_dir_exists("server-data"))
		mkdir("server-data", 0755);

	const char* mode = options && options->mode && *options->mode ? options->mode : "ctf";
	int bots = options ? options->bots_per_team : 4;
	if(bots < 0)
		bots = 0;
	if(bots > 16)
		bots = 16;
	bool friends = options && options->friends;

	char port_s[16], bots1_s[16], bots2_s[16], data_s[1100];
	snprintf(port_s, sizeof port_s, "%d", ls_port);
	/* The child server's --team-bots takes one count per team. */
	snprintf(bots1_s, sizeof bots1_s, "%d", bots);
	snprintf(bots2_s, sizeof bots2_s, "%d", bots);
	char cwd[1024];
	if(!getcwd(cwd, sizeof cwd))
		cwd[0] = 0;
	snprintf(data_s, sizeof data_s, "%s/server-data", cwd);

	const char* argv[24];
	int n = 0;
	argv[n++] = ls_binary;
	argv[n++] = "--profile";
	argv[n++] = "075";
	argv[n++] = "--listen"; /* a player's own match: private, not on any list */
	argv[n++] = "--port";
	argv[n++] = port_s;
	argv[n++] = "--root";
	argv[n++] = ls_root;
	argv[n++] = "--data";
	argv[n++] = data_s;
	argv[n++] = "--gamemode";
	argv[n++] = mode;
	argv[n++] = "--team-bots";
	argv[n++] = bots1_s;
	argv[n++] = bots2_s;
	if(friends) {
		localserver_next_code(); /* the one the setup screen showed, else a new one */
		argv[n++] = "--join-code";
		argv[n++] = ls_code;
	}
	if(options && options->map && options->map[0]) {
		argv[n++] = "--map";
		argv[n++] = (char*)options->map;
	}
	argv[n] = NULL;

	log_info("Local server: %s (%s, %d bots a team, port %d%s%s)", ls_binary, mode, bots, ls_port,
	         friends ? ", room " : "", friends ? ls_code : "");

	/* its log, where we look for the line that says it is up */
	if(!file_dir_exists("logs"))
		mkdir("logs", 0755);
	unlink(LS_LOG);

	pid_t pid = fork();
	if(pid < 0) {
		ls_fail("Could not start the local server (fork failed)");
		return false;
	}
	if(pid == 0) {
		int fd = open(LS_LOG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if(fd >= 0) {
			dup2(fd, 1);
			dup2(fd, 2);
			close(fd);
		}
		int nul = open("/dev/null", O_RDONLY);
		if(nul >= 0) {
			dup2(nul, 0);
			close(nul);
		}
		if(friends && options && options->password && *options->password)
			setenv("SP_JOIN_PASSWORD", options->password, 1);
		else
			unsetenv("SP_JOIN_PASSWORD");
		setenv("NO_COLOR", "1", 1);
		execv(ls_binary, (char* const*)argv);
		_exit(127);
	}
	ls_pid = pid;
	ls_state = LOCALSERVER_STARTING;
	ls_started_at = ls_now();
	if(!ls_atexit_set) {
		atexit(ls_atexit);
		ls_atexit_set = true;
	}
	return true;
}

static bool ls_log_has(const char* text) {
	FILE* f = fopen(LS_LOG, "rb");
	if(!f)
		return false;
	char buf[4096];
	bool found = false;
	size_t got, carry = 0;
	while(!found && (got = fread(buf + carry, 1, sizeof(buf) - 1 - carry, f)) > 0) {
		buf[carry + got] = 0;
		found = strstr(buf, text) != NULL;
		if(found) break;
		size_t len = carry + got;
		size_t keep = strlen(text) > 1 ? strlen(text) - 1 : 0;
		if(keep > len) keep = len;
		if(keep) memmove(buf, buf + len - keep, keep);
		carry = keep;
	}
	fclose(f);
	return found;
}

enum localserver_state localserver_poll(void) {
	if(ls_state == LOCALSERVER_READY && ls_pid) {
		int status = 0;
		pid_t dead = waitpid(ls_pid, &status, WNOHANG);
		if(dead == ls_pid) {
			ls_pid = 0;
			ls_fail("The local server stopped unexpectedly");
		}
		return ls_state;
	}
	if(ls_state != LOCALSERVER_STARTING)
		return ls_state;
	int status = 0;
	pid_t r = waitpid(ls_pid, &status, WNOHANG);
	if(r == ls_pid) {
		ls_pid = 0;
		ls_fail("The local server exited while starting (see logs/ngspades-server.log)");
		return ls_state;
	}
	if(ls_log_has("Server started")) {
		ls_state = LOCALSERVER_READY;
		log_info("Local server is up on port %d", ls_port);
	} else if(ls_now() - ls_started_at > LS_START_TIMEOUT) {
		localserver_stop();
		ls_fail("The local server took too long to start");
	}
	return ls_state;
}

void localserver_stop(void) {
	if(ls_pid) {
		kill(ls_pid, SIGTERM);
		double until = ls_now() + 3.0;
		int status;
		pid_t r = 0;
		while(ls_now() < until) {
			r = waitpid(ls_pid, &status, WNOHANG);
			if(r == ls_pid || (r < 0 && errno != EINTR))
				break;
			usleep(20000);
		}
		if(r != ls_pid) {
			kill(ls_pid, SIGKILL);
			while(waitpid(ls_pid, &status, 0) < 0 && errno == EINTR) {}
		}
		ls_pid = 0;
	}
	if(ls_state != LOCALSERVER_FAILED)
		ls_state = LOCALSERVER_STOPPED;
	ls_code[0] = 0;
}

bool localserver_running(void) {
	return ls_pid != 0;
}

int localserver_port(void) {
	return ls_port;
}

const char* localserver_code(void) {
	return ls_state == LOCALSERVER_READY || ls_state == LOCALSERVER_STARTING ? ls_code : "";
}

const char* localserver_next_code(void) {
	if(!ls_code[0]) {
		const char* code = p2p_code_generate();
		char shown[16];
		p2p_code_display(code, shown, sizeof shown);
		/* "XXXX - XXXX" -> "XXXX-XXXX" */
		snprintf(ls_code, sizeof ls_code, "%.4s-%.4s", shown, shown + 7);
	}
	return ls_code;
}

void localserver_forget_code(void) {
	if(!localserver_running())
		ls_code[0] = 0;
}

const char* localserver_error(void) {
	return ls_error;
}

#endif /* KS_LOCAL_SERVER */
