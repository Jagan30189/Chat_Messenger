#ifndef CHAT_H
#define CHAT_H

#define SERVER_PORT 5050
#define MAX_CLIENTS 64
#define MAX_USERS 300
#define MAX_GROUPS 80
#define MAX_MEMBERS 40
#define MAX_INVITES 500
#define USER_LEN 32
#define PASS_LEN 96
#define SALT_HEX_LEN 33
#define HASH_HEX_LEN 65
#define GROUP_LEN 32
#define LINE_LEN 2048
#define INPUT_CAP 4096

typedef struct {
    char username[USER_LEN];
    char salt[SALT_HEX_LEN];
    char hash[HASH_HEX_LEN];
} Account;

typedef struct {
    char name[GROUP_LEN];
    char owner[USER_LEN];
    int is_public;
    char members[MAX_MEMBERS][USER_LEN];
    int member_count;
} ChatGroup;

typedef struct {
    char group[GROUP_LEN];
    char username[USER_LEN];
} Invitation;

typedef struct {
    int fd;
    int active;
    int authenticated;
    char username[USER_LEN];
    char status[12];
    char input[INPUT_CAP];
    int input_used;
    long last_activity;
} Client;

#endif
