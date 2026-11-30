#define _POSIX_C_SOURCE 200809L
#include "chat.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define INVITE_LIMIT 200
#define POLL_COUNT (CLIENT_LIMIT + 1)

static Peer peers[CLIENT_LIMIT];
static Account accounts[ACCOUNT_LIMIT];
static Room rooms[ROOM_LIMIT];
static PendingInvite invites[INVITE_LIMIT];
static int account_count, room_count, invite_count;
static int listener = -1;

static void transmit(int fd, const char *message)
{
    size_t left = strlen(message);
    while (left > 0) {
        ssize_t sent = send(fd, message, left, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EINTR) continue;
            return;
        }
        message += sent;
        left -= (size_t)sent;
    }
}

static void answer(Peer *peer, const char *message)
{
    char packet[LINE_SIZE + 2];
    snprintf(packet, sizeof packet, "%s\n", message);
    transmit(peer->socket_fd, packet);
}

static int account_index(const char *name)
{
    for (int i = 0; i < account_count; ++i)
        if (strcmp(accounts[i].name, name) == 0) return i;
    return -1;
}

static int room_index(const char *name)
{
    for (int i = 0; i < room_count; ++i)
        if (strcmp(rooms[i].name, name) == 0) return i;
    return -1;
}

static int room_has_member(const Room *room, const char *name)
{
    for (int i = 0; i < room->member_count; ++i)
        if (strcmp(room->members[i], name) == 0) return 1;
    return 0;
}

static int peer_index_by_name(const char *name)
{
    for (int i = 0; i < CLIENT_LIMIT; ++i)
        if (peers[i].connected && peers[i].authenticated &&
            strcmp(peers[i].username, name) == 0) return i;
    return -1;
}

static void store_accounts(void)
{
    FILE *file = fopen("accounts.db", "w");
    if (!file) { perror("accounts.db"); return; }
    for (int i = 0; i < account_count; ++i)
        fprintf(file, "%s %s\n", accounts[i].name, accounts[i].password);
    fclose(file);
}

static void store_rooms(void)
{
    FILE *file = fopen("rooms.db", "w");
    if (!file) { perror("rooms.db"); return; }
    for (int i = 0; i < room_count; ++i) {
        fprintf(file, "%s %s", rooms[i].name, rooms[i].owner);
        for (int j = 0; j < rooms[i].member_count; ++j)
            fprintf(file, " %s", rooms[i].members[j]);
        fputc('\n', file);
    }
    fclose(file);
}

static void restore_data(void)
{
    char row[LINE_SIZE], first[USER_NAME], second[USER_PASS];
    FILE *file = fopen("accounts.db", "r");
    if (file) {
        while (account_count < ACCOUNT_LIMIT && fgets(row, sizeof row, file)) {
            if (sscanf(row, "%31s %63s", first, second) == 2) {
                strcpy(accounts[account_count].name, first);
                strcpy(accounts[account_count].password, second);
                ++account_count;
            }
        }
        fclose(file);
    }

    file = fopen("rooms.db", "r");
    if (file) {
        while (room_count < ROOM_LIMIT && fgets(row, sizeof row, file)) {
            char *save = NULL;
            char *token = strtok_r(row, " \t\r\n", &save);
            if (!token) continue;
            Room *room = &rooms[room_count];
            snprintf(room->name, sizeof room->name, "%s", token);
            token = strtok_r(NULL, " \t\r\n", &save);
            if (!token) continue;
            snprintf(room->owner, sizeof room->owner, "%s", token);
            while ((token = strtok_r(NULL, " \t\r\n", &save)) &&
                   room->member_count < ROOM_MEMBER_LIMIT) {
                snprintf(room->members[room->member_count],
                         USER_NAME, "%s", token);
                ++room->member_count;
            }
            ++room_count;
        }
        fclose(file);
    }
}

static void history_write(const char *room, const char *message)
{
    FILE *file = fopen("messages.log", "a");
    if (!file) return;
    time_t now = time(NULL);
    struct tm *clock_info = localtime(&now);
    char stamp[32] = "unknown-time";
    if (clock_info) strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", clock_info);
    fprintf(file, "[%s] [%s] %s", room, stamp, message);
    fclose(file);
}

static void show_room_history(Peer *peer, const char *room_name)
{
    int index = room_index(room_name);
    if (index < 0 || !room_has_member(&rooms[index], peer->username)) {
        answer(peer, "ERROR: room not found or access denied");
        return;
    }

    FILE *file = fopen("messages.log", "r");
    if (!file) { answer(peer, "No saved messages yet."); return; }

    char row[LINE_SIZE], output[LINE_SIZE] = "";
    char prefix[USER_NAME + 4];
    snprintf(prefix, sizeof prefix, "[%s]", room_name);
    while (fgets(row, sizeof row, file)) {
        if (strncmp(row, prefix, strlen(prefix)) == 0 &&
            strlen(output) + strlen(row) < sizeof output - 1)
            strcat(output, row);
    }
    fclose(file);
    if (output[0] == '\0') strcpy(output, "No messages in this room yet.");
    answer(peer, output);
}

static void announce_room(Room *room, const char *message)
{
    for (int m = 0; m < room->member_count; ++m) {
        int index = peer_index_by_name(room->members[m]);
        if (index >= 0) transmit(peers[index].socket_fd, message);
    }
}

static void list_online(Peer *peer)
{
    char result[LINE_SIZE] = "ONLINE:";
    for (int i = 0; i < CLIENT_LIMIT; ++i) {
        if (peers[i].connected && peers[i].authenticated) {
            strncat(result, " ", sizeof result - strlen(result) - 1);
            strncat(result, peers[i].username,
                    sizeof result - strlen(result) - 1);
        }
    }
    answer(peer, result);
}

static int has_invitation(const char *room, const char *user)
{
    for (int i = 0; i < invite_count; ++i)
        if (!strcmp(invites[i].room, room) &&
            !strcmp(invites[i].username, user)) return i;
    return -1;
}

static void remove_invitation(int index)
{
    if (index < 0 || index >= invite_count) return;
    invites[index] = invites[invite_count - 1];
    --invite_count;
}

static void command_register(Peer *peer, char *save)
{
    char *name = strtok_r(NULL, " \t", &save);
    char *password = strtok_r(NULL, " \t", &save);
    if (!name || !password || strlen(name) >= USER_NAME ||
        strlen(password) >= USER_PASS) {
        answer(peer, "Usage: /register username password (max 31/63 characters)");
    } else if (account_index(name) >= 0) {
        answer(peer, "ERROR: that username is already registered");
    } else if (account_count >= ACCOUNT_LIMIT) {
        answer(peer, "ERROR: account capacity reached");
    } else {
        strcpy(accounts[account_count].name, name);
        strcpy(accounts[account_count].password, password);
        ++account_count;
        store_accounts();
        answer(peer, "Registration complete. Sign in using /login username password");
    }
}

static void command_login(Peer *peer, char *save)
{
    char *name = strtok_r(NULL, " \t", &save);
    char *password = strtok_r(NULL, " \t", &save);
    if (!name || !password) {
        answer(peer, "Usage: /login username password");
        return;
    }
    int index = account_index(name);
    if (peer->authenticated) answer(peer, "ERROR: this connection is already signed in");
    else if (index < 0 || strcmp(accounts[index].password, password))
        answer(peer, "ERROR: incorrect username or password");
    else if (peer_index_by_name(name) >= 0)
        answer(peer, "ERROR: this account is already online");
    else {
        strcpy(peer->username, name);
        peer->authenticated = 1;
        answer(peer, "Welcome. Enter /help to see available commands.");
    }
}

static void dispatch(Peer *peer, char *line)
{
    char *save = NULL;
    char *command = strtok_r(line, " \t", &save);
    if (!command) return;

    if (!strcmp(command, "/register")) { command_register(peer, save); return; }
    if (!strcmp(command, "/login")) { command_login(peer, save); return; }
    if (!strcmp(command, "/quit")) { answer(peer, "Session closed."); shutdown(peer->socket_fd, SHUT_RDWR); return; }

    if (!peer->authenticated) {
        answer(peer, "Please sign in first using /login.");
        return;
    }

    if (!strcmp(command, "/help")) {
        answer(peer, "Commands: /users | /msg USER TEXT | /room ROOM | /invite ROOM USER | /join ROOM | /say ROOM TEXT | /history ROOM | /status | /quit");
    } else if (!strcmp(command, "/users")) {
        list_online(peer);
    } else if (!strcmp(command, "/status")) {
        int count = 0;
        for (int i = 0; i < CLIENT_LIMIT; ++i)
            if (peers[i].connected) ++count;
        char status[128];
        snprintf(status, sizeof status, "Hub active | connected=%d | signed-in=%d | rooms=%d",
                 count, account_count, room_count);
        answer(peer, status);
    } else if (!strcmp(command, "/msg")) {
        char *target = strtok_r(NULL, " \t", &save);
        char *body = save ? save : "";
        while (*body == ' ' || *body == '\t') ++body;
        if (!target || !*body) { answer(peer, "Usage: /msg USER message"); return; }
        int target_index = peer_index_by_name(target);
        if (target_index < 0) answer(peer, "ERROR: recipient is not online");
        else {
            char packet[LINE_SIZE + 100];
            snprintf(packet, sizeof packet, "[PRIVATE from %s] %s\n", peer->username, body);
            transmit(peers[target_index].socket_fd, packet);
            answer(peer, "Private message sent.");
        }
    } else if (!strcmp(command, "/room")) {
        char *name = strtok_r(NULL, " \t", &save);
        if (!name || strlen(name) >= USER_NAME) { answer(peer, "Usage: /room room_name"); return; }
        if (room_index(name) >= 0) { answer(peer, "ERROR: room name already exists"); return; }
        if (room_count >= ROOM_LIMIT) { answer(peer, "ERROR: room capacity reached"); return; }
        Room *room = &rooms[room_count++];
        strcpy(room->name, name);
        strcpy(room->owner, peer->username);
        strcpy(room->members[0], peer->username);
        room->member_count = 1;
        store_rooms();
        answer(peer, "Room created. You are its owner.");
    } else if (!strcmp(command, "/invite")) {
        char *room_name = strtok_r(NULL, " \t", &save);
        char *target = strtok_r(NULL, " \t", &save);
        int index = room_name ? room_index(room_name) : -1;
        if (index < 0 || !target) { answer(peer, "Usage: /invite ROOM USER"); return; }
        Room *room = &rooms[index];
        if (strcmp(room->owner, peer->username)) answer(peer, "Only the room owner can invite.");
        else if (account_index(target) < 0) answer(peer, "ERROR: account does not exist");
        else if (room_has_member(room, target)) answer(peer, "That user is already a member.");
        else if (has_invitation(room_name, target) >= 0) answer(peer, "An invitation is already pending.");
        else if (invite_count >= INVITE_LIMIT) answer(peer, "Invitation queue is full.");
        else {
            strcpy(invites[invite_count].room, room_name);
            strcpy(invites[invite_count].username, target);
            ++invite_count;
            int target_index = peer_index_by_name(target);
            if (target_index >= 0) {
                char notice[128];
                snprintf(notice, sizeof notice, "INVITATION: %s invited you to room %s\n",
                         peer->username, room_name);
                transmit(peers[target_index].socket_fd, notice);
            }
            answer(peer, "Invitation recorded. The user can accept with /join ROOM.");
        }
    } else if (!strcmp(command, "/join")) {
        char *name = strtok_r(NULL, " \t", &save);
        int index = name ? room_index(name) : -1;
        if (index < 0) answer(peer, "ERROR: room does not exist");
        else if (room_has_member(&rooms[index], peer->username)) answer(peer, "You are already in this room.");
        else if (has_invitation(name, peer->username) < 0) answer(peer, "ERROR: no invitation for this room");
        else if (rooms[index].member_count >= ROOM_MEMBER_LIMIT) answer(peer, "ERROR: room is full");
        else {
            strcpy(rooms[index].members[rooms[index].member_count++], peer->username);
            remove_invitation(has_invitation(name, peer->username));
            store_rooms();
            answer(peer, "You joined the room.");
        }
    } else if (!strcmp(command, "/say")) {
        char *name = strtok_r(NULL, " \t", &save);
        char *body = save ? save : "";
        while (*body == ' ' || *body == '\t') ++body;
        int index = name ? room_index(name) : -1;
        if (index < 0 || !*body) { answer(peer, "Usage: /say ROOM message"); return; }
        if (!room_has_member(&rooms[index], peer->username)) {
            answer(peer, "ERROR: you are not a member of this room"); return;
        }
        char packet[LINE_SIZE + 100];
        snprintf(packet, sizeof packet, "[%s] %s: %s\n", name, peer->username, body);
        history_write(name, packet);
        announce_room(&rooms[index], packet);
    } else if (!strcmp(command, "/history")) {
        char *name = strtok_r(NULL, " \t", &save);
        if (!name) answer(peer, "Usage: /history ROOM");
        else show_room_history(peer, name);
    } else {
        answer(peer, "Unknown command. Use /help.");
    }
}

static void disconnect_peer(int index)
{
    if (!peers[index].connected) return;
    close(peers[index].socket_fd);
    memset(&peers[index], 0, sizeof peers[index]);
    peers[index].socket_fd = -1;
}

static int open_listener(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return -1; }

    int enabled = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof enabled);

    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((unsigned short)port);

    if (bind(fd, (struct sockaddr *)&address, sizeof address) < 0 ||
        listen(fd, CLIENT_LIMIT) < 0) {
        perror("bind/listen");
        close(fd);
        return -1;
    }
    return fd;
}

static void accept_peer(void)
{
    int fd = accept(listener, NULL, NULL);
    if (fd < 0) { if (errno != EINTR) perror("accept"); return; }

    for (int i = 0; i < CLIENT_LIMIT; ++i) {
        if (!peers[i].connected) {
            peers[i].socket_fd = fd;
            peers[i].connected = 1;
            peers[i].authenticated = 0;
            peers[i].input_length = 0;
            answer(&peers[i], "Connected to the Chat Hub. Register or login.");
            return;
        }
    }
    transmit(fd, "Server is at its connection limit.\n");
    close(fd);
}

static void receive_peer(int index)
{
    Peer *peer = &peers[index];
    char chunk[512];
    ssize_t amount = recv(peer->socket_fd, chunk, sizeof chunk, 0);
    if (amount <= 0) { disconnect_peer(index); return; }

    for (ssize_t i = 0; i < amount; ++i) {
        if (chunk[i] == '\n') {
            peer->input[peer->input_length] = '\0';
            dispatch(peer, peer->input);
            peer->input_length = 0;
            if (!peer->connected) return;
        } else if (chunk[i] != '\r') {
            if (peer->input_length < INPUT_SIZE - 1)
                peer->input[peer->input_length++] = chunk[i];
            else {
                answer(peer, "ERROR: command is too long");
                peer->input_length = 0;
            }
        }
    }
}

int main(int argc, char **argv)
{
    int port = argc > 1 ? atoi(argv[1]) : CHAT_PORT;
    if (port < 1 || port > 65535) {
        fprintf(stderr, "Port must be between 1 and 65535.\n");
        return EXIT_FAILURE;
    }

    signal(SIGPIPE, SIG_IGN);
    restore_data();
    listener = open_listener(port);
    if (listener < 0) return EXIT_FAILURE;

    for (int i = 0; i < CLIENT_LIMIT; ++i) peers[i].socket_fd = -1;
    printf("Chat Hub is listening on TCP port %d\n", port);
    printf("Architecture: one poll loop manages all client sockets.\n");

    while (1) {
        struct pollfd watch[POLL_COUNT];
        int map[POLL_COUNT];
        nfds_t used = 1;
        watch[0].fd = listener;
        watch[0].events = POLLIN;
        watch[0].revents = 0;

        for (int i = 0; i < CLIENT_LIMIT; ++i) {
            if (!peers[i].connected) continue;
            watch[used].fd = peers[i].socket_fd;
            watch[used].events = POLLIN;
            watch[used].revents = 0;
            map[used] = i;
            ++used;
        }

        int ready = poll(watch, used, -1);
        if (ready < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            break;
        }

        if (watch[0].revents & POLLIN) accept_peer();

        for (nfds_t i = 1; i < used; ++i) {
            int peer_index = map[i];
            if (!peers[peer_index].connected) continue;
            if (watch[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                disconnect_peer(peer_index);
            } else if (watch[i].revents & POLLIN) {
                receive_peer(peer_index);
            }
        }
    }

    close(listener);
    return EXIT_SUCCESS;
}
