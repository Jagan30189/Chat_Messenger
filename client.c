#define _POSIX_C_SOURCE 200809L
#include "chat.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int server_socket = -1;
static volatile int running = 1;
static pthread_mutex_t write_lock = PTHREAD_MUTEX_INITIALIZER;

static int send_line(const char *line)
{
    size_t left = strlen(line), sent = 0;
    pthread_mutex_lock(&write_lock);
    while (sent < left) {
        ssize_t n = send(server_socket, line + sent, left - sent, MSG_NOSIGNAL);
        if (n <= 0) { pthread_mutex_unlock(&write_lock); return -1; }
        sent += (size_t)n;
    }
    pthread_mutex_unlock(&write_lock);
    return 0;
}
static void *receiver(void *unused)
{
    (void)unused;
    char data[LINE_LEN + 1];
    while (running) {
        ssize_t n = recv(server_socket, data, LINE_LEN, 0);
        if (n <= 0) break;
        data[n] = '\0';
        printf("\n%s", data);
        if (data[n - 1] != '\n') putchar('\n');
        printf("chat> "); fflush(stdout);
    }
    running = 0;
    return NULL;
}
static void *heartbeat(void *unused)
{
    (void)unused;
    while (running) {
        for (int i = 0; i < 25 && running; ++i) sleep(1);
        if (running && send_line("/ping\n") < 0) break;
    }
    return NULL;
}
int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Usage: %s SERVER_IP [PORT]\n", argv[0]); return 1;
    }
    int port = argc == 3 ? atoi(argv[2]) : SERVER_PORT;
    if (port < 1 || port > 65535) { fprintf(stderr, "Invalid port\n"); return 1; }
    signal(SIGPIPE, SIG_IGN);
    server_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (server_socket < 0) { perror("socket"); return 1; }
    struct sockaddr_in server;
    memset(&server, 0, sizeof server);
    server.sin_family = AF_INET; server.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, argv[1], &server.sin_addr) != 1) {
        fprintf(stderr, "Invalid IPv4 address\n"); close(server_socket); return 1;
    }
    if (connect(server_socket, (struct sockaddr *)&server, sizeof server) < 0) {
        perror("connect"); close(server_socket); return 1;
    }
    puts("Connected to Advanced Chat Hub. Type /help after login.");
    pthread_t rx, hb;
    if (pthread_create(&rx, NULL, receiver, NULL) != 0 ||
        pthread_create(&hb, NULL, heartbeat, NULL) != 0) {
        perror("pthread_create"); running = 0; shutdown(server_socket, SHUT_RDWR);
        close(server_socket); return 1;
    }

    char line[LINE_LEN];
    while (running) {
        printf("chat> "); fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) break;
        if (send_line(line) < 0) break;
        if (!strncmp(line, "/quit", 5)) break;
    }
    running = 0;
    shutdown(server_socket, SHUT_RDWR);
    close(server_socket);
    pthread_join(rx, NULL);
    pthread_join(hb, NULL);
    return 0;
}
