#include "peer.h"

/* globals shared with the other files (extern in peer.h) */
int  g_update_interval = 900;   //global values, later updated by config file
char g_tracker_ip[64] = "127.0.0.1"; 
int  g_tracker_port = 5001;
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
	

	//Read server address and port from configuration file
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

	g_update_interval = update_interval;
	mkdir("media", 0755);
	mkdir("cache", 0755);
	clear_port_files();                  //listeners from a previous run are gone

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
			
			//reuse the port if this file is already hosted, else reserve a new one
			int host_port = port_read(args[1]);
			int listenfd = -1;
			if (host_port < 0 && (listenfd = open_listener_auto(&host_port)) < 0) {
				printf("Error: no free port to host %s\n", args[1]);
				continue;
			}

			char create_req[600];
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

			if (strstr(msg, "succ") != NULL) {
				if (listenfd >= 0) {              //not hosted yet, start now
					spawn_host(listenfd, args[1], host_port);
					port_write(args[1], host_port);
				}
			} else if (listenfd >= 0) {
				close(listenfd);                   //tracker file already exists
			}
		}
		
		else if(strncmp(args[0], "GET", 3) == 0){
			if (i < 2) { printf("Usage: GET <filename>.track\n"); continue; }
			if (fetch_tracker_file(args[1]) == 0)
				printf("Saved cache/%s\n", args[1]);
			else
				printf("GET failed\n");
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

void xtract_fname(const char *msg, char* fname) {
    int i = 0;
    while (msg[i+4] != '\0') { //GET filename.track
        fname[i] = msg[i+4];
        i++;
    }
    fname[i] = '\0';
    return;
}

void alarm_handler(int sig) {
	//This function will be called when the alarm signal is received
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
		buffer[strcspn(buffer, "\n")] = 0; //Remove newline character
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
