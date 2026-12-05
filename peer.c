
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
#include "definitions.h"

typedef struct { long s, e; } range;
#define MAX_PEERS  64
#define MAX_RANGES 256
#define CHUNK_SIZE  (256 * 1024)
#define MAX_HOSTED  64

static char g_tracker_ip[64] = "127.0.0.1"; //global values, later updated by config file
static int  g_tracker_port = 5001;

static int  host_file_auto(const char *filename);
static int open_listener_auto(int *port_out);
static int spawn_host(int listenfd, const char *filename, int port);
static int  parts_cover(const char *name, long start, long end);
void xtract_fname(const char *msg, char* fname); //used with GET
char *calculate_md5(const char *filename); //used with CREATETRACKER
char *get_local_ip(); //used with CREATETRACKER and UPDATETRACKER
void alarm_handler(int sig); //used with UPDATETRACKER
void updateTracker(const char *filename);
void host_file(const char *filename, int port);
static int fetch_segment(const char *ip, int port, const char *name,
                         long start, long end, FILE *out);
static void handle_peer(int connfd, const char *filename);
static int write_all(int fd, const char *buf, size_t len);
static int read_line(int fd, char *buf, size_t max);
static int  listFilesOfType(const char *dir_path, const char *ext,
                            char names[][256], int max);
static int  download_range(const char *ip, int port, const char *name,
                           long start, long end);
static pid_t start_watcher(const char *dir);
volatile sig_atomic_t sockid;
volatile sig_atomic_t server_port;

void main(int argc,char *argv[]){
   	char *server_address = "127.0.0.1";
	server_port=5001;
	int tracker_port=5001;
	int update_interval=900; // 15 minutes in seconds
	char shared_folder[256] = "./torrents";
	//alarm(update_interval);
	//signal(SIGALRM, alarm_handler); //signal isnt working right now
	

	// Read server address and port from configuration file
	FILE *file = fopen("clientThreadConfig.cfg", "r");
	char buffer[256];
	while (fgets(buffer, sizeof(buffer), file) != NULL){
		char *linearg = strtok(buffer, " ");
		if (strcmp(linearg, "TRACKER_IP") == 0) {
			server_address = strdup(strtok(NULL, " \r\n"));
		} else if (strcmp(linearg, "TRACKER_PORT") == 0) {
			tracker_port = atoi(strdup(strtok(NULL, " \r\n")));
		} else if (strcmp(linearg, "UPDATE_INTERVAL_SECONDS") == 0) {
			update_interval = atoi(strdup(strtok(NULL, " \r\n")));
		}
	}
	fclose(file);
	file = fopen("serverThreadConfig.cfg", "r");
	while (fgets(buffer, sizeof(buffer), file) != NULL){
		char *linearg = strtok(buffer, " ");
		if (strcmp(linearg, "LISTEN_PORT") == 0) {
			server_port = atoi(strdup(strtok(NULL, " \r\n")));
		}
	}
	fclose(file);

	snprintf(g_tracker_ip, sizeof(g_tracker_ip), "%s", server_address); //update globals
	g_tracker_port = tracker_port;

	pid_t watcher_pid = start_watcher("cache");

    char cmd[256];
	char cmdTok[256]; //so that original command is not modified when tokenized, incase needed
	char *args[10]; // Array to hold command arguments

	while (strcmp(cmd, "EXIT") != 0){
		struct sockaddr_in server_addr;
		int sockid;
		char msg[1024];
			
		if ((sockid = socket(AF_INET,SOCK_STREAM,0))==-1){//create socket
			printf("socket cannot be created\n"); exit(0);
		}
												
		server_addr.sin_family = AF_INET;//host byte order
		server_addr.sin_port = htons(tracker_port);// convert to network byte order

		if (inet_pton(AF_INET, server_address, &server_addr.sin_addr) != 1) {
    		printf("Bad server address\n"); exit(0);
		}

		if (connect(sockid ,(struct sockaddr *) &server_addr,sizeof(struct sockaddr))==-1){//connect and error check
			printf("Cannot connect to server\n");
			printf("errno: %i\n", errno);
			exit(0);
		}

		/* If connected successfully*/
	
		printf("Enter command: ");
		fgets(cmd, sizeof(cmd), stdin);
		if (cmd[0] == '\n') {
			continue; // Skip empty commands
		}
		cmd[strcspn(cmd, "\n")] = 0; // Remove the newline character
		strcpy(cmdTok,cmd); //so that original command is not modified when tokenized, incase needed
		args[0] = strtok(cmdTok, " "); // Tokenize the command
		int i = 1;
		while ((args[i] = strtok(NULL, " \n\0")) != NULL) {
			i++;
		}
		args[i] = NULL; // Null-terminate the array

		if(strcmp(cmd, "LIST") == 0){
			const char* list_req="REQ LIST";
			if((write(sockid,list_req,strlen(list_req))) < 0){//inform the server of the list request
				printf("Send_request  failure\n"); exit(0);
			}
		
			int n; //store length of read data
        	if((n = read(sockid,(char *)&msg,sizeof(msg)))< 0){// read what server has said
				printf("Read  failure\n"); exit(0); 
			}

			msg[n] = '\0'; //append null terminator to read message
    		printf("%s\n", msg);
		}
		
		else if(strcmp(args[0], "CREATETRACKER") == 0){
			char fileName[256], description[256], md5[33], ip[16];
			long fileSize;
			if (i < 2) {
				printf("Error: CREATETRACKER command requires 1 argument.\n");
				continue;
			}
			char filepath[300];
			snprintf(filepath, sizeof(filepath), "media/%s", args[1]);

			FILE *file = fopen(filepath, "r");
			if (file == NULL) {
				printf("Error: Could not open file %s\n", filepath);
				continue;
			}

			fseek(file, 0, SEEK_END);
			fileSize = ftell(file);
			fclose(file);

			strcpy(ip, get_local_ip());
			strncpy(md5, calculate_md5(filepath), sizeof(md5));
			
			// reserve the port first, so the tracker file advertises the real one
			int host_port;
			int listenfd = open_listener_auto(&host_port);
			if (listenfd < 0) {
				printf("Error: no free port to host %s\n", args[1]);
				continue;
			}

			char create_req[600]; //256 + 256 + 33 + 10 + 16 + extra for command and spaces
			//Format is: CREATETRACKER <filename> <filesize> <description> <md5> <ip> <port>
			sprintf(create_req, "createtracker %s %ld %s %s %s %d\n",
					args[1], fileSize, args[2], md5, ip, host_port);
			printf("Sending request: %s\n", create_req);
			if((write(sockid,create_req,strlen(create_req))) < 0){
				printf("Send_request  failure\n"); exit(0);
			}

			int n;
			if((n = read(sockid,(char *)&msg,sizeof(msg)))< 0){
				printf("Read  failure\n"); exit(0);
			}
			msg[n] = '\0';
			printf("%s\n", msg);

			if (strstr(msg, "succ") != NULL)
				spawn_host(listenfd, args[1], host_port);  // tracker accepted it: start serving
			else
				close(listenfd);                            // e.g. tracker file already exists
		}
		
		else if(strncmp(args[0], "GET", 3) == 0){ //get command
			//IMPLEMENT GET FUNCTIONALITY HERE
			printf("%s",cmd);
			send(sockid, cmd, strlen(cmd), 0);
			int n = recv(sockid, (char*)&msg, sizeof(msg), 0); //REP GET
			send(sockid, "CONFIRM", 7, 0);
			msg[n] = '\0';
			printf("%s\n", msg);
			char flocation[256];
                        sprintf(flocation, "cache/%s", args[1]);
	                FILE* fptr = fopen(flocation, "w");
	                if (fptr == NULL) {
                                printf("FILE FAILED TO OPEN\n");
                                exit(0);
                        }
                        int loop = 1;
                        while (loop > 0) {
                            n = recv(sockid, (char *)&msg, sizeof(msg), 0);
                            msg[n] = '\0';
                          	printf("line %d: %s\n", loop, msg);
                            char* end = strstr(msg, "REP GET END");
                            if (end) {
                              //IMPLEMENT MD5 CHECK HERE
                              loop = 0;
                              end[0] = '\0';
                            }
                            else {
                              loop++;
                            }
                            fputs(msg, fptr);
                            send(sockid, "CONFIRM", 7, 0);
                        }
                        fclose(fptr);
		}

		else if(strcmp(args[0], "UPDATETRACKER") == 0){
			char update_req[600], ip[16];
			long fileSize;
			if (i < 2) {
				printf("Error: UPDATETRACKER command requires 1 argument.\n");
				continue;
			}
			
			//opening file to get filesize
			char filepath[300];
			snprintf(filepath, sizeof(filepath), "media/%s", args[1]);

			FILE *file = fopen(filepath, "r");
			if (file == NULL) {
				printf("Error: Could not open file %s\n", filepath);
				continue;
			}
			fseek(file, 0, SEEK_END);
			fileSize = ftell(file);
			fclose(file);

			strcpy(ip, get_local_ip());

			sprintf(update_req, "updatetracker %s %d %ld %s %d\n", args[1], 0, fileSize, ip, server_port);
			printf("Sending request: %s\n", update_req);
			if((write(sockid,update_req,strlen(update_req))) < 0){//inform the server of the update request
				printf("Send_request  failure\n"); exit(0);
			}

			int n; //store length of read data
        	if((n = read(sockid,(char *)&msg,sizeof(msg)))< 0){// read what server has said
				printf("Read  failure\n"); exit(0); 
			}

			msg[n] = '\0'; //append null terminator to read message
    		printf("%s\n", msg);
		}

		else if (strcmp(args[0], "DOWNLOAD") == 0) {
			if (i < 6) {
				printf("Usage: DOWNLOAD <ip> <port> <filename> <start> <end>\n");
				continue;
			}

			char *ip = args[1];
			int port = atoi(args[2]);
			char *name = args[3];
			long start = atol(args[4]);
			long end = atol(args[5]);

			char outpath[300];
			snprintf(outpath, sizeof(outpath), "media/%s", name);

			FILE *out = fopen(outpath, "r+b");
			if (out == NULL) out = fopen(outpath, "w+b");
			if (out == NULL) {
				printf("Error: cannot open %s\n", outpath);
				continue;
			}

			if (fetch_segment(ip, port, name, start, end, out) == 0)
				printf("Got bytes %ld-%ld into %s\n", start, end, outpath);
			else
				printf("fetch_segment failed\n");

			fclose(out);
		}

		else if (strcmp(args[0], "HOST") == 0 && i >= 3) {
			host_file(args[1], atoi(args[2]));
		}

		close(sockid);
		//printf("Connection closed\n");
	}
	if (watcher_pid > 0) kill(watcher_pid, SIGTERM);
	exit(0);
}	     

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

static int spawn_host(int listenfd, const char *filename, int port) {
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
static int open_listener_auto(int *port_out) {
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
	char req[512], reqName[256];
	long start, end;

	if (read_line(connfd, req, sizeof(req)) <= 0) return;

	if (sscanf(req, "SEND %255s %ld %ld", reqName, &start, &end) != 3) {
		write_all(connfd, "ERROR bad request\n", 18);
		return;
	}
	if (strcmp(reqName, filename) != 0) {
		write_all(connfd, "ERROR unknown file\n", 19);
		return;
	}

	char path[300];
	snprintf(path, sizeof(path), "media/%s", filename);
	FILE *fp = fopen(path, "rb");
	
	if (fp == NULL) {
		write_all(connfd, "ERROR cannot open file\n", 23);
		return;
	}

	fseek(fp, 0, SEEK_END);
	long fileSize = ftell(fp);
	if (start < 0 || end > fileSize || start >= end) {
		write_all(connfd, "ERROR bad range\n", 16);
		fclose(fp);
		return;
	}

	if (!parts_cover(filename, start, end)) {
		write_all(connfd, "ERROR range not available\n", strlen("ERROR range not available\n"));
		fclose(fp);
		return;
	}

	fseek(fp, start, SEEK_SET);
	char buf[1024];
	long remaining = end - start;
	while (remaining > 0) {
		size_t want = remaining < (long)sizeof(buf) ? remaining : sizeof(buf);
		size_t got = fread(buf, 1, want, fp);
		if (got == 0) break;
		if (write_all(connfd, buf, got) < 0) break;
		remaining -= got;
	}
	fclose(fp);
}

static int fetch_segment(const char *ip, int port, const char *name,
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

	char req[512];
	snprintf(req, sizeof(req), "SEND %s %ld %ld\n", name, start, end);
	if (write_all(fd, req, strlen(req)) < 0) { close(fd); return -1; }

	fseek(out, start, SEEK_SET);
	long remaining = end - start;
	char buf[1024];
	int first = 1;

	while (remaining > 0) {
		size_t want = remaining < (long)sizeof(buf) ? remaining : sizeof(buf);
		ssize_t n = read(fd, buf, want);
		if (n <= 0) { close(fd); return -1; }          //peer closed early or error
		if (first && n >= 5 && strncmp(buf, "ERROR", 5) == 0) {
			close(fd);
			return -1;                                  //host rejected the request
		}
		first = 0;
		fwrite(buf, 1, n, out);
		remaining -= n;
	}

	fflush(out);
	close(fd);
	return 0;
}

void xtract_fname(const char *msg, char* fname) {
    int i = 0;
    while (msg[i+4] != '\0') { //GET filename.track
        fname[i] = msg[i+4];
        i++;
    }
    fname[i] = '\0';
    return;
}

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

void alarm_handler(int sig) {
	// This function will be called when the alarm signal is received
	printf("Alarm signal received. Performing automatic updates...\n");
	char shared_folder[256] = "./shared";
	FILE *file = fopen("serverThreadConfig.cfg", "r");
	char buffer[256];
	while (fgets(buffer, sizeof(buffer), file)) {
		char *linearg = strtok(buffer, " ");
		if (strcmp(linearg, "SHARED_FOLDER") == 0) {
			strncpy(shared_folder, strtok(NULL, " \r\n"), sizeof(shared_folder));
		}
	}
	fclose(file);
	char filepath[256];
	strcpy(filepath, shared_folder);
	strcat(filepath, "/shared.txt");
	file = fopen(filepath, "r");
	if (file == NULL) {
		printf("Error: Could not open shared.txt in %s\n", shared_folder);
		return;
	}
	while (fgets(buffer, sizeof(buffer), file)) {
		buffer[strcspn(buffer, "\n")] = 0; // Remove newline character
		updateTracker(buffer);
	}
	fclose(file);

}

void updateTracker(const char *filename) {
	char update_req[600], ip[16], msg[1024];
	long fileSize;
	int i;
			
	//opening file to get filesize
	char filepath[300];
	snprintf(filepath, sizeof(filepath), "media/%s", filename);

	FILE *file = fopen(filepath, "r");
	if (file == NULL) {
		printf("Error: Could not open file %s\n", filename);
		return;
	}
	fseek(file, 0, SEEK_END);
	fileSize = ftell(file);
	fclose(file);

	//Format is: UPDATETRACKER <filename> <start_byte> <end_byte> <ip> <port>
	strcpy(ip, get_local_ip());
	sprintf(update_req, "updatetracker %s %d %ld %s %d\n", filename, 0, fileSize, ip, server_port);
	printf("Sending request: %s\n", update_req);
	if((write(sockid,update_req,strlen(update_req))) < 0){//inform the server of the update request
		printf("Send_request  failure\n"); exit(0);
	}

	int n; //store length of read data
    if((n = read(sockid,(char *)&msg,sizeof(msg)))< 0){// read what server has said
		printf("Read  failure\n"); exit(0); 
	}

	msg[n] = '\0'; //append null terminator to read message
    printf("%s\n", msg);
}

//write() can send fewer bytes than asked, so loop until done
static int write_all(int fd, const char *buf, size_t len) {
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
static int read_line(int fd, char *buf, size_t max) {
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
static int listFilesOfType(const char *dir_path, const char *ext,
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

static int download_range(const char *ip, int port, const char *name,
                          long start, long end) {
    char outpath[300];
    snprintf(outpath, sizeof(outpath), "media/%s", name);

    FILE *out = fopen(outpath, "r+b");
    if (out == NULL) out = fopen(outpath, "w+b");
    if (out == NULL) {
        fprintf(stderr, "Error: cannot open %s\n", outpath);
        return -1;                   // replaces `continue`
    }

    int rc = fetch_segment(ip, port, name, start, end, out);
    fclose(out);
    return rc;                       // 0 on success, -1 on failure
}

typedef struct {
    char ip[16];
    int  port;
    long start, end;      // byte range [start, end) this peer has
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

static void parts_path(const char *name, char *out, size_t n) {
	snprintf(out, n, "media/%s.parts", name);
}

// returns how many ranges are held, or -1 if there is no sidecar (file is complete)
static int parts_load(const char *name, range *r, int max) {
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

// atomic rewrite, so a listener never reads a half-written list
static void parts_save(const char *name, const range *r, int n) {
	char path[300], tmp[320];
	parts_path(name, path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	for (int i = 0; i < n; i++) fprintf(f, "%ld %ld\n", r[i].s, r[i].e);
	fclose(f);
	rename(tmp, path);
}

static int parts_cover(const char *name, long start, long end) {
	range r[MAX_RANGES];
	int n = parts_load(name, r, MAX_RANGES);
	if (n < 0) return 1;                 // no sidecar: whole file is present
	long cur = start;
	int progress = 1;
	while (cur < end && progress) {
		progress = 0;
		for (int i = 0; i < n; i++)
			if (r[i].s <= cur && cur < r[i].e) { cur = r[i].e; progress = 1; }
	}
	return cur >= end;
}

// add [s,e) to r[], merging with any range it overlaps or touches
static void range_add(range *r, int *n, long s, long e) {
	for (int i = 0; i < *n; ) {
		if (r[i].s <= e && s <= r[i].e) {
			if (r[i].s < s) s = r[i].s;
			if (r[i].e > e) e = r[i].e;
			r[i] = r[--(*n)];
		} else i++;
	}
	r[(*n)++] = (range){s, e};
}

//tell the tracker we hold [start,end) of name, reachable on our port
static int send_update(const char *name, long start, long end, int port) {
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

	const char *ip = get_local_ip();
	char req[600];
	snprintf(req, sizeof(req), "updatetracker %s %ld %ld %s %d\n",
	         name, start, end, ip ? ip : "", port);
	if (write_all(fd, req, strlen(req)) < 0) { close(fd); return -1; }

	char reply[256];
	int n = read(fd, reply, sizeof(reply) - 1);
	close(fd);
	if (n <= 0) return -1;
	reply[n] = '\0';
	return strstr(reply, "succ") ? 0 : -1;
}

//one listener per file, started the first time we see that file
static struct { char name[256]; int port; } hosted[MAX_HOSTED];
static int nhosted = 0;

static int get_host_port(const char *name) {
	for (int i = 0; i < nhosted; i++)
		if (strcmp(hosted[i].name, name) == 0) return hosted[i].port;
	if (nhosted >= MAX_HOSTED) return -1;
	int port = host_file_auto(name);
	if (port < 0) return -1;
	snprintf(hosted[nhosted].name, sizeof(hosted[nhosted].name), "%s", name);
	hosted[nhosted++].port = port;
	return port;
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
            long piece_end = (next - cur > CHUNK_SIZE) ? cur + CHUNK_SIZE : next;
            if (*ngot >= MAX_RANGES) return -1;
            if (download_range(p->ip, p->port, t->name, cur, piece_end) != 0) return -1;

            range_add(got, ngot, cur, piece_end);
            parts_save(t->name, got, *ngot);          // listener can serve it now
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

static pid_t start_watcher(const char *dir) {
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return -1; }
    if (pid > 0) return pid;             //parent carries on to the command loop

    // child
    pid_t parent = getppid();
    while (getppid() == parent) {        //exit if the main process dies
        char names[32][256];
        int n = listFilesOfType(dir, ".track", names, 32);

        for (int k = 0; k < n; k++) {
            char path[600], donepath[620];
            snprintf(path, sizeof(path), "%s/%s", dir, names[k]);
            if (process_track(path) == 0) {
                snprintf(donepath, sizeof(donepath), "%s.done", path);
                rename(path, donepath);  //no longer matches ".track"
                printf("\n[watcher] finished %s\n", names[k]);
                fflush(stdout);
            }
        }
        sleep(2);
    }
    _exit(0);
}