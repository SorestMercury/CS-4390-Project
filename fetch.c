#include "peer.h"

#define PEER_TIMEOUT_SEC 5      //give up on a silent/dead peer after this long
#define MAX_WORKERS      8      //segments downloading at the same time

int fetch_segment(const char *ip, int port, const char *name,
                         long start, long end, FILE *out) {
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd == -1) return -1;

	//a dead or stalled peer must fail fast so its segment can go to another peer
	struct timeval tv = { PEER_TIMEOUT_SEC, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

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

            printf("downloading %ld to %ld bytes of %s from %s %d\n",
                next_req, e, name, ip, port);
            printf("> ");//new prompt after each request for user
            fflush(stdout);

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

//download [start,end) of name from one peer into media/<name>
static int download_range(const char *ip, int port, const char *name,
                          long start, long end) {
    char outpath[300];
    snprintf(outpath, sizeof(outpath), "media/%s", name);

    //"r+b" never truncates, so several threads can write different ranges of the
    //same file at once. process_track creates the file before any thread starts.
    FILE *out = fopen(outpath, "r+b");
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

//multithreaded download. Uses threads instead of fork() so that got/pieces can be shared among all downloader threads

enum { PIECE_PENDING, PIECE_INFLIGHT, PIECE_DONE };

typedef struct { long s, e; int state; } dl_piece;
typedef struct { char ip[16]; int port; int busy; int dead; } dl_peer;

typedef struct {
    const track_info *t;
    int host_port;                 //our own listener, for updatetracker (<=0: none)
    range *got; int *ngot;         //byte ranges we hold (also saved in the .parts file)
    dl_peer peers[MAX_PEERS];      //distinct peers, newest timestamp first
    int npeers;
    dl_piece *pieces; int npieces; //segments still to fetch, in file order
    int inflight;                  //threads currently running
    pthread_mutex_t m;             //protects everything above
    pthread_cond_t cv;             //signalled whenever a thread finishes
} dl_ctx;

typedef struct { dl_ctx *c; int piece, peer; } dl_job;

static pthread_mutex_t tracker_lock;

//does this peer (any of its tracker entries) have all of [s,e)?
static int peer_covers(const dl_ctx *c, const dl_peer *p, long s, long e) {
    for (int i = 0; i < c->t->num_peers; i++) {
        const track_peer *tp = &c->t->peers[i];
        if (tp->port == p->port && strcmp(tp->ip, p->ip) == 0 &&
            tp->start <= s && e <= tp->end)
            return 1;
    }
    return 0;
}

//cut the bytes we don't have into segments of at most SEGMENT_SIZE. Segments also
//break at every range boundary in the tracker file, so each one is either fully
//inside or fully outside what a given peer has.
static int build_pieces(dl_ctx *c, const range *got, int ngot) {
    const track_info *t = c->t;
    int cap = 64, n = 0;
    dl_piece *pcs = malloc(cap * sizeof(*pcs));
    if (!pcs) return -1;

    long cur = 0;
    while (cur < t->size) {
        int covered = 0;
        for (int i = 0; i < ngot; i++)
            if (got[i].s <= cur && cur < got[i].e) { cur = got[i].e; covered = 1; break; }
        if (covered) continue;

        long lim = t->size;
        if (lim - cur > SEGMENT_SIZE) lim = cur + SEGMENT_SIZE;
        for (int i = 0; i < ngot; i++)
            if (got[i].s > cur && got[i].s < lim) lim = got[i].s;
        for (int i = 0; i < t->num_peers; i++) {
            if (t->peers[i].start > cur && t->peers[i].start < lim) lim = t->peers[i].start;
            if (t->peers[i].end   > cur && t->peers[i].end   < lim) lim = t->peers[i].end;
        }

        if (n == cap) {
            cap *= 2;
            dl_piece *bigger = realloc(pcs, cap * sizeof(*pcs));
            if (!bigger) { free(pcs); return -1; }
            pcs = bigger;
        }
        pcs[n].s = cur; pcs[n].e = lim; pcs[n].state = PIECE_PENDING;
        n++;
        cur = lim;
    }
    c->pieces = pcs;
    c->npieces = n;
    return 0;
}

//one thread = one segment from one peer
static void *download_worker(void *arg) {
    dl_job *j = arg;
    dl_ctx *c = j->c;
    dl_piece *pc = &c->pieces[j->piece];
    dl_peer *pr = &c->peers[j->peer];
    long s = pc->s, e = pc->e;               //never change once the pieces are built

    // printf("downloading %ld to %ld bytes of %s from %s %d\n",
    //        s, e, c->t->name, pr->ip, pr->port);
    // fflush(stdout);

    int rc = download_range(pr->ip, pr->port, c->t->name, s, e);

    //only after the whole segment arrived: update the record file ...
    pthread_mutex_lock(&c->m);
    if (rc == 0) {
        pc->state = PIECE_DONE;
        range_add(c->got, c->ngot, s, e);
        parts_save(c->t->name, c->got, *c->ngot);     //listener can serve it now
    } else {
        pc->state = PIECE_PENDING;                    //another peer will pick it up
        pr->dead = 1;                                 //don't try this peer again this pass
    }
    pthread_mutex_unlock(&c->m);

    //... then tell the tracker
    if (rc == 0) {
        if (c->host_port > 0) {
            pthread_mutex_lock(&tracker_lock);
            int u = send_update(c->t->name, s, e, c->host_port);
            pthread_mutex_unlock(&tracker_lock);
            if (u != 0)
                fprintf(stderr, "tracker update failed for %s\n", c->t->name);
        }
    } else {
        fprintf(stderr, "segment %ld-%ld from %s:%d failed, will retry from another peer\n",
                s, e, pr->ip, pr->port);
    }

    pthread_mutex_lock(&c->m);
    pr->busy = 0;
    c->inflight--;
    pthread_cond_broadcast(&c->cv);
    pthread_mutex_unlock(&c->m);
    free(j);
    return NULL;
}

//hand out segments until all are done or no live peer can supply what is left
static void run_downloads(dl_ctx *c) {
    int first = 0;                           //every segment before this one is done
    pthread_mutex_lock(&c->m);
    for (;;) {
        while (first < c->npieces && c->pieces[first].state == PIECE_DONE) first++;

        int can_start = (c->inflight < MAX_WORKERS &&
                         *c->ngot + c->inflight < MAX_RANGES);
        int pi = -1, pk = -1;

        //lowest pending segment that a live, idle peer can serve; peers[] is newest first
        for (int i = first; i < c->npieces && pi < 0 && can_start; i++) {
            if (c->pieces[i].state != PIECE_PENDING) continue;
            for (int k = 0; k < c->npeers; k++) {
                dl_peer *p = &c->peers[k];
                if (p->dead || p->busy) continue;
                if (peer_covers(c, p, c->pieces[i].s, c->pieces[i].e)) { pi = i; pk = k; break; }
            }
        }

        if (pi < 0) {
            if (c->inflight == 0) break;     //nothing running and nothing assignable: finished or stuck
            pthread_cond_wait(&c->cv, &c->m);//a thread finishing may free a peer or return a segment
            continue;
        }

        dl_job *j = malloc(sizeof(*j));
        if (!j) break;
        j->c = c; j->piece = pi; j->peer = pk;
        c->pieces[pi].state = PIECE_INFLIGHT;
        c->peers[pk].busy = 1;
        c->inflight++;

        pthread_t th;
        if (pthread_create(&th, NULL, download_worker, j) != 0) {
            c->pieces[pi].state = PIECE_PENDING;
            c->peers[pk].busy = 0;
            c->peers[pk].dead = 1;           //avoid retrying forever
            c->inflight--;
            free(j);
            continue;
        }
        pthread_detach(th);
    }
    pthread_mutex_unlock(&c->m);
}

static int cmp_newest_first(const void *a, const void *b) {
    const track_peer *x = a, *y = b;
    return (y->timestamp > x->timestamp) - (y->timestamp < x->timestamp);
}

static int process_track(const char *path) {
    track_info t;
    if (parse_track_file(path, &t) != 0) {
        fprintf(stderr, "parse failed: %s\n", path);
        return -1;
    }
    fprintf(stderr, "parsed %s: size=%ld peers=%d\n", t.name, t.size, t.num_peers);

    qsort(t.peers, t.num_peers, sizeof(track_peer), cmp_newest_first);

    //resume from what we already hold; a new download starts with nothing
    range got[MAX_RANGES];
    int ngot = parts_load(t.name, got, MAX_RANGES);
    if (ngot < 0) { ngot = 0; parts_save(t.name, got, 0); }

    //start hosting (once per file) so each piece can be shared as soon as it arrives
    int host_port = get_host_port(t.name);
    if (host_port < 0)
        fprintf(stderr, "cannot host %s, downloading only\n", t.name);

    //create the output file once, before any thread starts (threads only open it "r+b")
    char outpath[300];
    snprintf(outpath, sizeof(outpath), "media/%s", t.name);
    FILE *touch = fopen(outpath, "ab");
    if (touch) fclose(touch);

    dl_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.t = &t;
    ctx.host_port = host_port;
    ctx.got = got;
    ctx.ngot = &ngot;
    pthread_mutex_init(&ctx.m, NULL);
    pthread_cond_init(&ctx.cv, NULL);

    //distinct peers (a peer can have several range lines), newest first, minus ourselves
    const char *self_ip = get_local_ip();
    for (int k = 0; k < t.num_peers && ctx.npeers < MAX_PEERS; k++) {
        track_peer *p = &t.peers[k];
        if (self_ip && host_port > 0 && p->port == host_port &&
            strcmp(p->ip, self_ip) == 0) {
            fprintf(stderr, "skipping self entry %s:%d\n", p->ip, p->port);
            continue;
        }
        int dup = 0;
        for (int i = 0; i < ctx.npeers; i++)
            if (ctx.peers[i].port == p->port && strcmp(ctx.peers[i].ip, p->ip) == 0) { dup = 1; break; }
        if (dup) continue;
        snprintf(ctx.peers[ctx.npeers].ip, sizeof(ctx.peers[0].ip), "%s", p->ip);
        ctx.peers[ctx.npeers].port = p->port;
        ctx.npeers++;
    }

    if (build_pieces(&ctx, got, ngot) != 0) {
        fprintf(stderr, "out of memory\n");
        pthread_mutex_destroy(&ctx.m);
        pthread_cond_destroy(&ctx.cv);
        return -1;
    }
    run_downloads(&ctx);                 //returns when every worker thread has finished
    free(ctx.pieces);
    pthread_mutex_destroy(&ctx.m);
    pthread_cond_destroy(&ctx.cv);

    long total = 0;
    for (int i = 0; i < ngot; i++) total += got[i].e - got[i].s;
    if (total != t.size) {
        fprintf(stderr, "only got %ld of %ld bytes\n", total, t.size);
        return -1;                       //sidecar stays, next pass resumes
    }

    char *sum = calculate_md5(outpath);
    if (sum == NULL || strcmp(sum, t.md5) != 0) {
        fprintf(stderr, "md5 check failed for %s\n", t.name);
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
    signal(SIGPIPE, SIG_IGN);            //a peer dying mid-write must not kill the watcher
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
                printf("\nFile %s download complete\n", names[k]);
                printf("> ");//new prompt for user
                fflush(stdout);
            }
        }
        sleep(2);
    }
    _exit(0);
}