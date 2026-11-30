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
#include <unistd.h>

static int connection = -1;
static volatile int keep_running = 1;

static void *incoming_feed(void *unused)
{
    (void)unused;
    char message[LINE_SIZE + 1];

    while (keep_running) {
        ssize_t count = recv(connection, message, LINE_SIZE, 0);
        if (count <= 0) break;
        message[count] = '\0';
        printf("\n%s", message);
        if (message[count - 1] != '\n') putchar('\n');
        printf("chat> ");
        fflush(stdout);
    }
    keep_running = 0;
    return NULL;
}

static int connect_to_hub(const char *ip, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return -1; }

    struct sockaddr_in hub;
    memset(&hub, 0, sizeof hub);
    hub.sin_family = AF_INET;
    hub.sin_port = htons((unsigned short)port);

    if (inet_pton(AF_INET, ip, &hub.sin_addr) != 1) {
        fprintf(stderr, "Invalid IPv4 address: %s\n", ip);
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&hub, sizeof hub) < 0) {
        perror("connect");
        close(fd);
        return -1;
    }
    return fd;
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Usage: %s SERVER_IP [PORT]\n", argv[0]);
        return EXIT_FAILURE;
    }

    int port = argc == 3 ? atoi(argv[2]) : CHAT_PORT;
    if (port < 1 || port > 65535) {
        fprintf(stderr, "Invalid port number.\n");
        return EXIT_FAILURE;
    }

    signal(SIGPIPE, SIG_IGN);
    connection = connect_to_hub(argv[1], port);
    if (connection < 0) return EXIT_FAILURE;

    puts("Connected. Type /help after login.");
    pthread_t receiver;
    if (pthread_create(&receiver, NULL, incoming_feed, NULL) != 0) {
        perror("pthread_create");
        close(connection);
        return EXIT_FAILURE;
    }

    char line[LINE_SIZE];
    while (keep_running) {
        printf("chat> ");
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) break;
        size_t length = strlen(line);
        size_t sent = 0;
        while (sent < length) {
            ssize_t n = send(connection, line + sent, length - sent, MSG_NOSIGNAL);
            if (n <= 0) { keep_running = 0; break; }
            sent += (size_t)n;
        }
        if (!strncmp(line, "/quit", 5)) break;
    }

    keep_running = 0;
    shutdown(connection, SHUT_RDWR);
    close(connection);
    pthread_join(receiver, NULL);
    return EXIT_SUCCESS;
}
