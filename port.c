#include "peer.h"

//which port each hosted file is on (shared by main and the watcher)
static void port_path(const char *name, char *out, size_t n) {
	snprintf(out, n, "media/%s.port", name);
}

int port_read(const char *name) {
	char path[300];
	port_path(name, path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int port = -1;
	if (fscanf(f, "%d", &port) != 1) port = -1;
	fclose(f);
	return port;
}

void port_write(const char *name, int port) {
	char path[300];
	port_path(name, path, sizeof(path));
	FILE *f = fopen(path, "w");
	if (!f) return;
	fprintf(f, "%d\n", port);
	fclose(f);
}

void clear_port_files(void) {
	DIR *dir = opendir("media");
	if (!dir) return;
	struct dirent *e;
	while ((e = readdir(dir)) != NULL) {
		if (ends_with(e->d_name, ".port")) {
			char path[300];
			snprintf(path, sizeof(path), "media/%s", e->d_name);
			remove(path);
		}
	}
	closedir(dir);
}
