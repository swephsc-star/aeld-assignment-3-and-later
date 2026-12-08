#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <syslog.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/queue.h>
#include <time.h>

#define PORT "9000"
#define CHUNK_SIZE 1024
#define DATAFILE "/var/tmp/aesdsocketdata"

static volatile sig_atomic_t shutdown_requested = 0;
static pthread_mutex_t file_mutex = PTHREAD_MUTEX_INITIALIZER;
static int serverfd = -1;

struct thread_data {
	pthread_t thread_id;
	int clientfd;
	char ip[INET_ADDRSTRLEN];
	bool complete;
	SLIST_ENTRY(thread_data) entries;
};

SLIST_HEAD(thread_list, thread_data);
static struct thread_list threads = SLIST_HEAD_INITIALIZER(threads);

static void signal_handler(int sig)
{
    (void)sig;
    shutdown_requested = 1;
    
    if(serverfd != -1)
    {
    	shutdown(serverfd, SHUT_RDWR);
    }
}

static int create_server_socket(void)
{
    struct addrinfo hints;
    struct addrinfo *result = NULL;

    memset(&hints, 0, sizeof(hints));

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    if (getaddrinfo(NULL, PORT, &hints, &result) != 0)
    {
        return -1;
    }

    int sockfd = socket(result->ai_family,
                        result->ai_socktype,
                        result->ai_protocol);

    if (sockfd == -1)
    {
        freeaddrinfo(result);
        return -1;
    }

    int enable = 1;

    setsockopt(sockfd,
               SOL_SOCKET,
               SO_REUSEADDR,
               &enable,
               sizeof(enable));

    if (bind(sockfd,
             result->ai_addr,
             result->ai_addrlen) == -1)
    {
        close(sockfd);
        freeaddrinfo(result);
        return -1;
    }

    freeaddrinfo(result);

    if (listen(sockfd, 10) == -1)
    {
        close(sockfd);
        return -1;
    }

    return sockfd;
}

static int receive_packet(int clientfd,
                          char **packet,
                          size_t *packet_length)
{
    char buffer[CHUNK_SIZE];

    size_t used = 0;
    size_t allocated = CHUNK_SIZE;

    *packet = malloc(allocated);

    if (!*packet)
    {
        return -1;
    }

    while (!shutdown_requested)
    {
        ssize_t received =
            recv(clientfd,
                 buffer,
                 sizeof(buffer),
                 0);

        if (received <= 0)
        {
            free(*packet);
            *packet = NULL;
            return -1;
        }
        
        while (used + (size_t)received > allocated)
        {
            allocated += CHUNK_SIZE;

            char *tmp =
                realloc(*packet, allocated);

            if (!tmp)
            {
                free(*packet);
                *packet = NULL;
                return -1;
            }

            *packet = tmp;
        }

        memcpy(*packet + used,
               buffer,
               received);

        if (memchr(buffer, '\n', received))
        {
            used += received;
            *packet_length = used;
            return 0;
        }

        used += received;
    }

    free(*packet);
    *packet = NULL;
    return -1;
}

static int append_to_file(const char *data,
                          size_t length)
{
    int fd =
        open(DATAFILE,
             O_CREAT | O_WRONLY | O_APPEND,
             0644);

    if (fd == -1)
    {
        return -1;
    }

    size_t written = 0;

    while (written < length)
    {
        ssize_t rc =
            write(fd,
                  data + written,
                  length - written);

        if (rc <= 0)
        {
            close(fd);
            return -1;
        }

        written += rc;
    }

    close(fd);
    return 0;
}

static int send_file_to_client(int clientfd)
{
    int fd = open(DATAFILE, O_RDONLY);

    if (fd == -1)
    {
        return -1;
    }

    char buffer[CHUNK_SIZE];

    ssize_t bytes_read;

    while ((bytes_read =
                read(fd,
                     buffer,
                     sizeof(buffer))) > 0)
    {
        size_t offset = 0;

        while (offset < (size_t)bytes_read)
        {
            ssize_t sent =
                send(clientfd,
                     buffer + offset,
                     bytes_read - offset,
                     0);

            if (sent <= 0)
            {
                close(fd);
                return -1;
            }

            offset += sent;
        }
    }

    close(fd);
    return 0;
}

static void *client_thread(void *arg)
{
	struct thread_data *thread = (struct thread_data *)arg;
	
	char *packet = NULL;
	size_t packet_length = 0;
	
	if(receive_packet(thread->clientfd, &packet, &packet_length) == 0)
	{
		pthread_mutex_lock(&file_mutex);
		if(append_to_file(packet, packet_length) == 0)
		{
			send_file_to_client(thread->clientfd);
		}
		pthread_mutex_unlock(&file_mutex);
	}
	
	free(packet);
	syslog(LOG_INFO, "Closed connection from %s", thread->ip);
	close(thread->clientfd);
	thread->complete = true;
	
	return NULL;	
}

static void *timestamp_thread(void *arg)
{
	while(!shutdown_requested)
	{
		for (int i = 0; i< 10 && !shutdown_requested; i++)
		{
			sleep(1);
		}
		
		time_t t = time(NULL);
		
		struct tm tm_info;
		
		localtime_r(&t, &tm_info);
		
		char timestamp[128];
		
		strftime(
			timestamp,
			sizeof(timestamp),
			"timestamp:%a, %d %b %Y %H:%M:%S %z\n",
			&tm_info);
			
		pthread_mutex_lock(&file_mutex);
		
		append_to_file(timestamp, strlen(timestamp));
		
		pthread_mutex_unlock(&file_mutex);
	}
	
	return NULL;
}

int main(int argc, char *argv[])
{
    bool daemon_mode = false;

    if (argc == 2 &&
        strcmp(argv[1], "-d") == 0)
    {
        daemon_mode = true;
    }

    openlog("aesdsocket",
            LOG_PID,
            LOG_USER);

    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));

    sa.sa_handler = signal_handler;

    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    serverfd = create_server_socket();

    if (serverfd == -1)
    {
        return EXIT_FAILURE;
    }

    if (daemon_mode)
    {
        pid_t pid = fork();

        if (pid > 0)
        {
            return EXIT_SUCCESS;
        }

        setsid();
    }

	pthread_t timestamp_tid;
	
	pthread_create(
		&timestamp_tid,
		NULL,
		timestamp_thread,
		NULL);

    while (!shutdown_requested)
    {
    
    	struct thread_data *curr = SLIST_FIRST(&threads);
    	
    	while (curr)
    	{
    		struct thread_data *next = SLIST_NEXT(curr, entries);
    		
    		if(curr->complete)
    		{
    			pthread_join(
    				curr->thread_id,
    				NULL);
    				
    			SLIST_REMOVE(
    				&threads,
    				curr,
    				thread_data,
    				entries);
    				
    			free(curr);
    		}
    		curr = next;
    	}
    	
        struct sockaddr_in client_addr;
        socklen_t len = sizeof(client_addr);

        int clientfd =
            accept(serverfd,
                   (struct sockaddr *)&client_addr,
                   &len);

        if (clientfd == -1)
        {
        	if(shutdown_requested)
        	{
        		break;
        	}
        	
            continue;
        }

        char ip[INET_ADDRSTRLEN];

        inet_ntop(AF_INET,
                  &client_addr.sin_addr,
                  ip,
                  sizeof(ip));

        syslog(LOG_INFO,
               "Accepted connection from %s",
               ip);

        //if (receive_packet(clientfd,
        //                   &packet,
        //                   &packet_length) == 0)
        //{
        //    append_to_file(packet,
        //                   packet_length);
		//
        //    send_file_to_client(clientfd);
        //}

        //free(packet);

        //syslog(LOG_INFO,
        //       "Closed connection from %s",
        //       ip);

        //close(clientfd);

		struct thread_data *thread = malloc(sizeof(*thread));
		
		if(NULL == thread)
		{
			close(clientfd);
			continue;
		}
		
		thread->clientfd = clientfd;
		thread->complete = false;
		
		strncpy(
			thread->ip,
			ip,
			sizeof(thread->ip) - 1);
			
		thread->ip[sizeof(thread->ip) - 1] = '\0';

		if(pthread_create(
			&thread->thread_id,
			NULL,
			client_thread,
			thread) != 0)
		{
			close(clientfd);
			free(thread);
			continue;
		}
			
		SLIST_INSERT_HEAD(
			&threads,
			thread,
			entries);
    }
    
    struct thread_data *thread;
    
    SLIST_FOREACH(thread, &threads, entries)
    {
    	shutdown(thread->clientfd, SHUT_RDWR);
    }
    
    while(!SLIST_EMPTY(&threads))
    {
    	struct thread_data *thread = SLIST_FIRST(&threads);
    	
    	pthread_join(thread->thread_id, NULL);
    	SLIST_REMOVE_HEAD(&threads, entries);
    	free(thread);
    }

    close(serverfd);

    unlink(DATAFILE);

	pthread_join(timestamp_tid, NULL);

	pthread_mutex_destroy(&file_mutex);
	
    closelog();

    return EXIT_SUCCESS;
}
