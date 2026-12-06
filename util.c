#include "peer.h"

char *calculate_md5(const char *filename) {
	int pipefd[2];
    pid_t pid;
    char buffer[4096];
    ssize_t bytesRead;

	if (pipe(pipefd) == -1) {
		perror("pipe");
		exit(EXIT_FAILURE);
	}

	pid = fork();
	if (pid == -1) {
		perror("fork");
		exit(EXIT_FAILURE);
	}
	
	if (pid == 0) { // Child process
		close(pipefd[0]); // Close read end of the pipe
		dup2(pipefd[1], STDOUT_FILENO); // Redirect stdout to the write end of the pipe
		close(pipefd[1]); // Close the original write end of the pipe

		execlp("md5sum", "md5sum", filename, (char *)NULL);
		perror("execlp");
		exit(EXIT_FAILURE);
	} else { // Parent process
		close(pipefd[1]); // Close write end of the pipe

		bytesRead = read(pipefd[0], buffer, sizeof(buffer) - 1);
		if (bytesRead == -1) {
			perror("read");
			exit(EXIT_FAILURE);
		}
		buffer[bytesRead] = '\0'; // Null-terminate the string

		close(pipefd[0]); // Close read end of the pipe

		wait(NULL); // Wait for child process to finish

		char *md5 = strtok(buffer, " "); // Extract MD5 hash from output
		return md5;
	}
}

char *get_local_ip() {
	struct ifaddrs *ifaddr, *ifa;
	int family;
	char *ip = NULL;

	if (getifaddrs(&ifaddr) == -1) {
		perror("getifaddrs");
		exit(EXIT_FAILURE);
	}

	for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
		if (ifa->ifa_addr == NULL)
			continue;

		family = ifa->ifa_addr->sa_family;

		// Check for IPv4 address
		if (family == AF_INET) {
			if (strcmp(ifa->ifa_name, "lo") == 0) // Skip loopback interface
				continue;
			struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
			ip = inet_ntoa(sa->sin_addr);
			break; // Stop after finding the first IPv4 address
		}
	}

	freeifaddrs(ifaddr);

	return ip;
}

//read exactly len bytes; -1 if the peer closes early or errors
int read_full(int fd, char *buf, size_t len) {
	size_t got = 0;
	while (got < len) {
		ssize_t n = read(fd, buf + got, len - got);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return -1;
		got += n;
	}
	return 0;
}

//write() can send fewer bytes than asked, so loop until done
int write_all(int fd, const char *buf, size_t len) {
	size_t sent = 0;
	while (sent < len) {
		ssize_t n = write(fd, buf + sent, len - sent);
		if (n < 0) {
			if (errno == EINTR) continue;
			return -1;
		}
		sent += n;
	}
	return 0;
}

//read until /n
int read_line(int fd, char *buf, size_t max) {
	size_t i = 0;
	while (i < max - 1) {
		char c;
		ssize_t n = read(fd, &c, 1);
		if (n <= 0) return (i == 0) ? -1 : (int)i;
		if (c == '\n') break;
		buf[i++] = c;
	}
	buf[i] = '\0';
	return (int)i;
}

// stores up to max matching filenames in names; returns how many were found
int listFilesOfType(const char *dir_path, const char *ext,
                           char names[][256], int max) {
    DIR *dir = opendir(dir_path);
    if (!dir) return 0;

    int count = 0;
    struct dirent *entry;
    while (count < max && (entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;

        const char *dot = strrchr(entry->d_name, '.');
        if (dot && dot != entry->d_name && strcmp(dot, ext) == 0)
            snprintf(names[count++], 256, "%s", entry->d_name);
    }

    closedir(dir);
    return count;
}

void parts_path(const char *name, char *out, size_t n) {
	snprintf(out, n, "media/%s.parts", name);
}

//returns how many ranges are held, or -1 if there is no sidecar (file is complete)
int parts_load(const char *name, range *r, int max) {
	char path[300];
	parts_path(name, path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int n = 0;
	long s, e;
	while (n < max && fscanf(f, "%ld %ld", &s, &e) == 2) {
		r[n].s = s; r[n].e = e; n++;
	}
	fclose(f);
	return n;
}

//atomic rewrite, so a listener never reads a half-written list
void parts_save(const char *name, const range *r, int n) {
	char path[300], tmp[320];
	parts_path(name, path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	for (int i = 0; i < n; i++) fprintf(f, "%ld %ld\n", r[i].s, r[i].e);
	fclose(f);
	rename(tmp, path);
}

int parts_cover(const char *name, long start, long end) {
	range r[MAX_RANGES];
	int n = parts_load(name, r, MAX_RANGES);
	if (n < 0) return 1;                 //no sidecar: whole file is present
	long cur = start;
	int progress = 1;
	while (cur < end && progress) {
		progress = 0;
		for (int i = 0; i < n; i++)
			if (r[i].s <= cur && cur < r[i].e) { cur = r[i].e; progress = 1; }
	}
	return cur >= end;
}

//add [s,e) to r[], merging with any range it overlaps or touches
void range_add(range *r, int *n, long s, long e) {
	for (int i = 0; i < *n; ) {
		if (r[i].s <= e && s <= r[i].e) {
			if (r[i].s < s) s = r[i].s;
			if (r[i].e > e) e = r[i].e;
			r[i] = r[--(*n)];
		} else i++;
	}
	r[(*n)++] = (range){s, e};
}

int ends_with(const char *s, const char *suffix) {
	size_t a = strlen(s), b = strlen(suffix);
	return a >= b && strcmp(s + a - b, suffix) == 0;
}

//talking to the tracker
int connect_tracker(void) {
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd == -1) return -1;
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(g_tracker_port);
	if (inet_pton(AF_INET, g_tracker_ip, &addr.sin_addr) != 1 ||
	    connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
		close(fd);
		return -1;
	}
	return fd;
}
