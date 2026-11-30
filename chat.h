#ifndef CHAT_H
#define CHAT_H

#define CHAT_PORT 5050
#define CLIENT_LIMIT 40
#define ACCOUNT_LIMIT 100
#define ROOM_LIMIT 40
#define ROOM_MEMBER_LIMIT 20
#define USER_NAME 32
#define USER_PASS 64
#define LINE_SIZE 1024
#define INPUT_SIZE 4096

typedef struct {
    char name[USER_NAME];
    char password[USER_PASS];
} Account;

typedef struct {
    char name[USER_NAME];
    char owner[USER_NAME];
    char members[ROOM_MEMBER_LIMIT][USER_NAME];
    int member_count;
} Room;

typedef struct {
    int socket_fd;
    int connected;
    int authenticated;
    char username[USER_NAME];
    char input[INPUT_SIZE];
    int input_length;
} Peer;

typedef struct {
    char room[USER_NAME];
    char username[USER_NAME];
} PendingInvite;

#endif
