#include "peer.h"

static void handle_peer(int connfd, const char *filename);

static int open_listener(int port) {
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd == -1) return -1;

	int opt = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons(port);

	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == -1 ||
	    listen(fd, 10) == -1) {
		close(fd);
		return -1;
	}
	return fd;
}

static void serve_forever(int listenfd, const char *filename) {
	signal(SIGCHLD, SIG_IGN); //auto-reap per-connection handlers
	while (1) {
		struct sockaddr_in cli;
		socklen_t clilen = sizeof(cli);
		int connfd = accept(listenfd, (struct sockaddr *)&cli, &clilen);
		if (connfd == -1) {
			if (errno == EINTR) continue;
			perror("accept");
			continue;
		}
		if (fork() == 0) {
			close(listenfd);
			handle_peer(connfd, filename);
			close(connfd);
			exit(0);
		}
		close(connfd);
	}
}

int spawn_host(int listenfd, const char *filename, int port) {
	pid_t pid = fork();
	if (pid < 0) { perror("fork"); close(listenfd); return -1; }
	if (pid > 0) {
		close(listenfd);
		printf("Hosting %s on port %d (pid %d)\n", filename, port, pid);
		fflush(stdout);
		return 0;
	}
	prctl(PR_SET_PDEATHSIG, SIGTERM); //listener dies with the process that started it
	serve_forever(listenfd, filename);
	_exit(0);
}

//manual HOST command
void host_file(const char *filename, int port) {
	int fd = open_listener(port);
	if (fd < 0) { perror("bind"); return; }
	spawn_host(fd, filename, port);
}

//first free port at or above LISTEN_PORT; returns the listening fd, port via *port_out
int open_listener_auto(int *port_out) {
	for (int port = server_port; port < server_port + 100; port++) {
		int fd = open_listener(port);
		if (fd >= 0) { *port_out = port; return fd; }
	}
	return -1;
}

//used by the watcher: pick a port and start serving immediately
static int host_file_auto(const char *filename) {
	int port;
	int fd = open_listener_auto(&port);
	if (fd < 0) return -1;
	return spawn_host(fd, filename, port) == 0 ? port : -1;
}

static void handle_peer(int connfd, const char *filename) {
	char path[300];
	snprintf(path, sizeof(path), "media/%s", filename);
	FILE *fp = fopen(path, "rb");
	if (fp == NULL) {
		write_all(connfd, "ERROR cannot open file\n", strlen("ERROR cannot open file\n"));
		return;
	}

	char req[512], reqName[256], buf[CHUNK_BYTES];
	long start, end;

	while (read_line(connfd, req, sizeof(req)) > 0) {
		if (sscanf(req, "SEND %255s %ld %ld", reqName, &start, &end) != 3) {
			write_all(connfd, "ERROR bad request\n", strlen("ERROR bad request\n"));
			break;
		}
		if (strcmp(reqName, filename) != 0) {
			write_all(connfd, "ERROR unknown file\n", strlen("ERROR unknown file\n"));
			break;
		}
		if (end - start > CHUNK_BYTES) {            //1024-byte limit
			write_all(connfd, "<GET invalid>\n", strlen("<GET invalid>\n"));
			break;
		}

		fseek(fp, 0, SEEK_END);
		long fileSize = ftell(fp);
		if (start < 0 || end > fileSize || start >= end) {
			write_all(connfd, "ERROR bad range\n", strlen("ERROR bad range\n"));
			break;
		}
		if (!parts_cover(filename, start, end)) {
			write_all(connfd, "ERROR range not available\n", strlen("ERROR range not available\n"));
			break;
		}

		fseek(fp, start, SEEK_SET);
		size_t want = end - start;
		if (fread(buf, 1, want, fp) != want) break;
		if (write_all(connfd, buf, want) < 0) break;
	}
	fclose(fp);
}

//0 = tracker accepted, -1 = tracker answered but refused/ignored, -2 = unreachable
int send_update(const char *name, long start, long end, int port) {
	int fd = connect_tracker();
	if (fd < 0) return -2;

	const char *ip = get_local_ip();
	char req[600];
	snprintf(req, sizeof(req), "updatetracker %s %ld %ld %s %d\n",
	         name, start, end, ip ? ip : "", port);
	if (write_all(fd, req, strlen(req)) < 0) { close(fd); return -2; }

	char reply[256];
	int n = read(fd, reply, sizeof(reply) - 1);
	close(fd);
	if (n <= 0) return -1;               //no reply, tracker file doesn't exist
	reply[n] = '\0';
	return strstr(reply, "succ") ? 0 : -1;
}

//hosting and periodic refresh
int get_host_port(const char *name) {
	int port = port_read(name);
	if (port > 0) return port;           //already hosted (by the watcher or main)
	port = host_file_auto(name);
	if (port > 0) port_write(name, port);
	return port;
}

//announce what we hold of name; for incomplete files also fetch a fresh tracker file
//returns 0 if the tracker accepted an update, -1 if it refused, -2 if unreachable
static int announce_file(const char *name, int port) {
	range held[MAX_RANGES];
	int n = parts_load(name, held, MAX_RANGES);
	int rc = -1;

	if (n < 0) {                                    //complete file
		char path[300];
		struct stat st;
		snprintf(path, sizeof(path), "media/%s", name);
		if (stat(path, &st) == 0 && st.st_size > 0)
			rc = send_update(name, 0, st.st_size, port);
	} else {                                        //incomplete: announce what we hold
		for (int i = 0; i < n; i++) {
			int r = send_update(name, held[i].s, held[i].e, port);
			if (r == -2) return -2;
			if (r == 0) rc = 0;
		}
		if (rc != -2) {                             //ask for the latest peer list
			char trackname[300];
			snprintf(trackname, sizeof(trackname), "%s.track", name);
			fetch_tracker_file(trackname);
		}
	}
	return rc;
}

//every update interval, for each file in media/
void refresh_shared_files(void) {
	DIR *dir = opendir("media");
	if (!dir) return;

	int tracker_up = 1;
	struct dirent *e;
	while (tracker_up && (e = readdir(dir)) != NULL) {
		const char *name = e->d_name;
		if (name[0] == '.' || ends_with(name, ".parts") ||
		    ends_with(name, ".port") || ends_with(name, ".tmp"))
			continue;

		int port = port_read(name);
		int listenfd = -1;
		if (port < 0) {                             //not hosted yet: reserve a port first
			listenfd = open_listener_auto(&port);
			if (listenfd < 0) continue;
		}

		int rc = announce_file(name, port);
		if (listenfd >= 0) {
			if (rc == 0) {                          //tracker knows this file: start serving
				spawn_host(listenfd, name, port);
				port_write(name, port);
			} else {
				close(listenfd);                    //untracked file: don't host it
			}
		}
		if (rc == -2) tracker_up = 0;               //tracker down: stop until next interval
	}
	closedir(dir);
}
