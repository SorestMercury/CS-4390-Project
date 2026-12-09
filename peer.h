#ifndef PEER_H
#define PEER_H

#include <stdio.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <sys/wait.h>
#include <dirent.h>
#include <signal.h>
#include <stdbool.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <sys/time.h>
#include <pthread.h>
#include "definitions.h"

typedef struct { long s, e; } range;
#define MAX_PEERS  64
#define MAX_RANGES 256
#define SEGMENT_SIZE (256 * 1024)
#define CHUNK_BYTES  1024
#define REQ_WINDOW   32             //chunk requests kept in flight

//globals (defined in peer.c)
extern int  g_update_interval;
extern char g_tracker_ip[64];
extern int  g_tracker_port;
extern volatile sig_atomic_t sockid;
extern volatile sig_atomic_t server_port;

//util.c: socket I/O, directory listing, md5, local ip, .parts sidecar, tracker connect
int   read_full(int fd, char *buf, size_t len);
int   write_all(int fd, const char *buf, size_t len);
int   read_line(int fd, char *buf, size_t max);
int   listFilesOfType(const char *dir_path, const char *ext, char names[][256], int max);
int   ends_with(const char *s, const char *suffix);
char *calculate_md5(const char *filename);
char *get_local_ip(void);
int   connect_tracker(void);
void  parts_path(const char *name, char *out, size_t n);
int   parts_load(const char *name, range *r, int max);
void  parts_save(const char *name, const range *r, int n);
int   parts_cover(const char *name, long start, long end);
void  range_add(range *r, int *n, long s, long e);

//port.c: media/<file>.port bookkeeping
int   port_read(const char *name);
void  port_write(const char *name, int port);
void  clear_port_files(void);

//host.c: listeners, serving segments, announcing to the tracker
void  host_file(const char *filename, int port);
int   open_listener_auto(int *port_out);
int   spawn_host(int listenfd, const char *filename, int port);
int   send_update(const char *name, long start, long end, int port);
int   get_host_port(const char *name);
void  refresh_shared_files(void);

//fetch.c: downloading, .track files, the cache/ watcher
int   fetch_segment(const char *ip, int port, const char *name,
                    long start, long end, FILE *out);
int   fetch_tracker_file(const char *trackname);
pid_t start_watcher(const char *dir);

//peer.c: command loop
void  xtract_fname(const char *msg, char *fname);
void  alarm_handler(int sig);
void  updateTracker(const char *filename);

#endif
