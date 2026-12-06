#include "peer.h"

int fetch_segment(const char *ip, int port, const char *name,
                         long start, long end, FILE *out) {
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd == -1) return -1;

	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1 ||
	    connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
		close(fd);
		return -1;
	}

	fseek(out, start, SEEK_SET);
	long next_req = start;               //next byte we haven't asked for
	long next_rcv = start;               //next byte we're waiting for
	char buf[CHUNK_BYTES];
	int first = 1;

	while (next_rcv < end) {
		//keep up to REQ_WINDOW chunk requests in flight
		while (next_req < end && next_req - next_rcv < REQ_WINDOW * CHUNK_BYTES) {
			long e = next_req + CHUNK_BYTES;
			if (e > end) e = end;
			char req[512];
			snprintf(req, sizeof(req), "SEND %s %ld %ld\n", name, next_req, e);
			if (write_all(fd, req, strlen(req)) < 0) { close(fd); return -1; }
			next_req = e;
		}

		//receive the oldest outstanding chunk
		long want = end - next_rcv;
		if (want > CHUNK_BYTES) want = CHUNK_BYTES;
		if (read_full(fd, buf, want) < 0) { close(fd); return -1; }

		if (first && ((want >= 5  && strncmp(buf, "ERROR", 5) == 0) ||
		              (want >= 13 && strncmp(buf, "<GET invalid>", 13) == 0))) {
			close(fd);
			return -1;                   //host rejected the request
		}
		first = 0;

		if (fwrite(buf, 1, want, out) != (size_t)want) { close(fd); return -1; }
		next_rcv += want;
	}

	fflush(out);
	close(fd);
	return 0;
}

static int download_range(const char *ip, int port, const char *name,
                          long start, long end) {
    char outpath[300];
    snprintf(outpath, sizeof(outpath), "media/%s", name);

    FILE *out = fopen(outpath, "r+b");
    if (out == NULL) out = fopen(outpath, "w+b");
    if (out == NULL) {
        fprintf(stderr, "Error: cannot open %s\n", outpath);
        return -1;                  
    }

    int rc = fetch_segment(ip, port, name, start, end, out);
    fclose(out);
    return rc;                       //0 on success, -1 on failure
}

typedef struct {
    char ip[16];
    int  port;
    long start, end;      //byte range [start, end) this peer has
    long timestamp;
} track_peer;

typedef struct {
    char name[256];
    long size;
    char md5[33];
    track_peer peers[MAX_PEERS];
    int  num_peers;
} track_info;

static int parse_track_file(const char *path, track_info *t) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;

    memset(t, 0, sizeof(*t));
    char line[512];
    int have_name = 0, have_size = 0, have_md5 = 0;

    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '\0') continue;

        if (strncmp(line, "Filename:", 9) == 0) {
            have_name = (sscanf(line + 9, " %255s", t->name) == 1);
        } else if (strncmp(line, "Filesize:", 9) == 0) {
            have_size = (sscanf(line + 9, " %ld", &t->size) == 1);
        } else if (strncmp(line, "Md5:", 4) == 0) {
            have_md5 = (sscanf(line + 4, " %32s", t->md5) == 1);
        } else if (strncmp(line, "Description:", 12) == 0) {
            // not needed for downloading
        } else if (t->num_peers < MAX_PEERS) {
            track_peer *p = &t->peers[t->num_peers];
            if (sscanf(line, "%15[^:]:%d:%ld:%ld:%ld",
                       p->ip, &p->port, &p->start, &p->end, &p->timestamp) == 5)
                t->num_peers++;
        }
    }
    fclose(f);

    //incomplete (e.g. still being written) -> caller retries next pass
    return (have_name && have_size && have_md5 && t->num_peers > 0) ? 0 : -1;
}

//fetch cache/<trackname> from the tracker (same handshake your GET used)
int fetch_tracker_file(const char *trackname) {
	int fd = connect_tracker();
	if (fd < 0) return -1;

	char cmd[300], msg[1024];
	snprintf(cmd, sizeof(cmd), "GET %s", trackname);
	send(fd, cmd, strlen(cmd), 0);
	int n = recv(fd, msg, sizeof(msg) - 1, 0);          //REP GET BEGIN
	if (n <= 0) { close(fd); return -1; }
	send(fd, "CONFIRM", 7, 0);

	char path[300], tmp[320];
	snprintf(path, sizeof(path), "cache/%s", trackname);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);          //watcher ignores .tmp files
	FILE *f = fopen(tmp, "w");
	if (!f) { close(fd); return -1; }

	int done = 0;
	while (!done) {
		n = recv(fd, msg, sizeof(msg) - 1, 0);
		if (n <= 0) break;
		msg[n] = '\0';
		char *end = strstr(msg, "REP GET END");
		if (end) { *end = '\0'; done = 1; }
		fputs(msg, f);
		send(fd, "CONFIRM", 7, 0);
	}
	fclose(f);
	close(fd);

	if (!done) { remove(tmp); return -1; }
	rename(tmp, path);                   //atomic: the watcher never sees a half-written file
	return 0;
}

//download the part of peer p's range that isn't in got[] yet
static int fetch_missing(const track_info *t, const track_peer *p,
                         range *got, int *ngot, int host_port) {
    long cur = p->start;
    while (cur < p->end) {
        long next = p->end;
        int covered = 0;
        for (int i = 0; i < *ngot; i++) {
            if (got[i].s <= cur && cur < got[i].e) { cur = got[i].e; covered = 1; break; }
            if (got[i].s > cur && got[i].s < next) next = got[i].s;
        }
        if (covered) continue;

        while (cur < next) {
            long piece_end = (next - cur > SEGMENT_SIZE) ? cur + SEGMENT_SIZE : next;
            if (*ngot >= MAX_RANGES) return -1;
            if (download_range(p->ip, p->port, t->name, cur, piece_end) != 0) return -1;

            range_add(got, ngot, cur, piece_end);
            parts_save(t->name, got, *ngot);          //listener can serve it now
            if (host_port > 0 && send_update(t->name, cur, piece_end, host_port) != 0)
                fprintf(stderr, "[watcher] tracker update failed for %s\n", t->name);
            cur = piece_end;
        }
    }
    return 0;
}

static int cmp_newest_first(const void *a, const void *b) {
    const track_peer *x = a, *y = b;
    return (y->timestamp > x->timestamp) - (y->timestamp < x->timestamp);
}

static int process_track(const char *path) {
    track_info t;
    if (parse_track_file(path, &t) != 0) {
        fprintf(stderr, "[watcher] parse failed: %s\n", path);
        return -1;
    }
    fprintf(stderr, "[watcher] parsed %s: size=%ld peers=%d\n", t.name, t.size, t.num_peers);

    qsort(t.peers, t.num_peers, sizeof(track_peer), cmp_newest_first);

    //resume from what we already hold; a new download starts with nothing
    range got[MAX_RANGES];
    int ngot = parts_load(t.name, got, MAX_RANGES);
    if (ngot < 0) { ngot = 0; parts_save(t.name, got, 0); }

    //start hosting (once per file) so each piece can be shared as soon as it arrives
    int host_port = get_host_port(t.name);
    if (host_port < 0)
        fprintf(stderr, "[watcher] cannot host %s, downloading only\n", t.name);

    const char *self_ip = get_local_ip();
    for (int k = 0; k < t.num_peers; k++) {
        track_peer *p = &t.peers[k];
        if (self_ip && strcmp(p->ip, self_ip) == 0 &&
            (p->port == host_port || p->port == server_port)) {
            fprintf(stderr, "[watcher] skipping self entry %s:%d\n", p->ip, p->port);
            continue;
        }
        if (fetch_missing(&t, p, got, &ngot, host_port) != 0)
            fprintf(stderr, "[watcher] %s:%d failed, trying next peer\n", p->ip, p->port);
    }

    long total = 0;
    for (int i = 0; i < ngot; i++) total += got[i].e - got[i].s;
    if (total != t.size) {
        fprintf(stderr, "[watcher] only got %ld of %ld bytes\n", total, t.size);
        return -1;                       //sidecar stays, next pass resumes
    }

    char outpath[300];
    snprintf(outpath, sizeof(outpath), "media/%s", t.name);
    char *sum = calculate_md5(outpath);
    if (sum == NULL || strcmp(sum, t.md5) != 0) {
        fprintf(stderr, "[watcher] md5 check failed for %s\n", t.name);
        parts_save(t.name, got, 0);      //stop serving the bad data, start over
        return -1;
    }

    char partsfile[300];
    parts_path(t.name, partsfile, sizeof(partsfile));
    remove(partsfile);                   //complete: listener now serves the whole file
    if (host_port > 0) send_update(t.name, 0, t.size, host_port);
    return 0;
}

pid_t start_watcher(const char *dir) {
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return -1; }
    if (pid > 0) return pid;             //parent carries on to the command loop

    // child
    pid_t parent = getppid();
    time_t last_refresh = 0;             //0 = refresh on the first pass
    while (getppid() == parent) {        //exit if the main process dies
        if (time(NULL) - last_refresh >= g_update_interval) {
            refresh_shared_files();
            last_refresh = time(NULL);
        }

        char names[32][256];
        int n = listFilesOfType(dir, ".track", names, 32);
        for (int k = 0; k < n; k++) {
            char path[600];
            snprintf(path, sizeof(path), "%s/%s", dir, names[k]);
            if (process_track(path) == 0) {
                remove(path);            //delete the cached tracker file when done
                printf("\n[watcher] finished %s\n", names[k]);
                fflush(stdout);
            }
        }
        sleep(2);
    }
    _exit(0);
}