#define _POSIX_C_SOURCE 200809L
#include "chat.h"
#include "security.h"

#include <arpa/inet.h>
#include <ctype.h>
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

#define WATCH_MAX (MAX_CLIENTS + 2)
#define RATE_WINDOW 10
#define RATE_LIMIT 25

static Client clients[MAX_CLIENTS];
static Account accounts[MAX_USERS];
static ChatGroup groups[MAX_GROUPS];
static Invitation invitations[MAX_INVITES];
static int account_count, group_count, invite_count;
static int listener_fd = -1;
static int shutting_down;

static int safe_name(const char *s, size_t max)
{
    size_t n = strlen(s);
    if (n == 0 || n >= max) return 0;
    for (size_t i = 0; i < n; ++i)
        if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-') return 0;
    return 1;
}

static void send_text(int fd, const char *text)
{
    size_t left = strlen(text);
    while (left) {
        ssize_t n = send(fd, text, left, MSG_NOSIGNAL);
        if (n < 0) { if (errno == EINTR) continue; return; }
        if (n == 0) return;
        text += n; left -= (size_t)n;
    }
}

static void reply(Client *c, const char *text)
{
    char packet[LINE_LEN + 4];
    snprintf(packet, sizeof packet, "%.*s\n", LINE_LEN, text);
    send_text(c->fd, packet);
}

static int find_account(const char *name)
{
    for (int i = 0; i < account_count; ++i)
        if (!strcmp(accounts[i].username, name)) return i;
    return -1;
}
static int find_group(const char *name)
{
    for (int i = 0; i < group_count; ++i)
        if (!strcmp(groups[i].name, name)) return i;
    return -1;
}
static int online_index(const char *name)
{
    for (int i = 0; i < MAX_CLIENTS; ++i)
        if (clients[i].active && clients[i].authenticated &&
            !strcmp(clients[i].username, name)) return i;
    return -1;
}
static int member_of(const ChatGroup *g, const char *name)
{
    for (int i = 0; i < g->member_count; ++i)
        if (!strcmp(g->members[i], name)) return 1;
    return 0;
}
static int is_blocked(const char *owner, const char *other)
{
    FILE *f = fopen("blocks.db", "r");
    if (!f) return 0;
    char a[USER_LEN], b[USER_LEN];
    int found = 0;
    while (fscanf(f, "%31s %31s", a, b) == 2)
        if (!strcmp(a, owner) && !strcmp(b, other)) { found = 1; break; }
    fclose(f);
    return found;
}
static int invite_index(const char *group, const char *user)
{
    for (int i = 0; i < invite_count; ++i)
        if (!strcmp(invitations[i].group, group) &&
            !strcmp(invitations[i].username, user)) return i;
    return -1;
}
static void remove_invite(int index)
{
    if (index < 0 || index >= invite_count) return;
    invitations[index] = invitations[--invite_count];
}
static void save_accounts(void)
{
    FILE *f = fopen("accounts.db", "w");
    if (!f) { perror("accounts.db"); return; }
    for (int i = 0; i < account_count; ++i)
        fprintf(f, "%s|%s|%s\n", accounts[i].username,
                accounts[i].salt, accounts[i].hash);
    fclose(f);
}
static void save_groups(void)
{
    FILE *f = fopen("groups.db", "w");
    if (!f) { perror("groups.db"); return; }
    for (int i = 0; i < group_count; ++i) {
        ChatGroup *g = &groups[i];
        fprintf(f, "%s|%s|%d", g->name, g->owner, g->is_public);
        for (int j = 0; j < g->member_count; ++j)
            fprintf(f, "|%s", g->members[j]);
        fputc('\n', f);
    }
    fclose(f);
}
static void save_invites(void)
{
    FILE *f = fopen("invitations.db", "w");
    if (!f) return;
    for (int i = 0; i < invite_count; ++i)
        fprintf(f, "%s|%s\n", invitations[i].group, invitations[i].username);
    fclose(f);
}
static void load_data(void)
{
    char row[LINE_LEN];
    FILE *f = fopen("accounts.db", "r");
    if (f) {
        while (account_count < MAX_USERS && fgets(row, sizeof row, f)) {
            char *a = strtok(row, "|\r\n");
            char *b = strtok(NULL, "|\r\n");
            char *c = strtok(NULL, "|\r\n");
            if (a && b && c && safe_name(a, USER_LEN) &&
                strlen(b) == 32 && strlen(c) == 64) {
                strcpy(accounts[account_count].username, a);
                strcpy(accounts[account_count].salt, b);
                strcpy(accounts[account_count].hash, c);
                ++account_count;
            }
        }
        fclose(f);
    }
    f = fopen("groups.db", "r");
    if (f) {
        while (group_count < MAX_GROUPS && fgets(row, sizeof row, f)) {
            char *save = NULL;
            char *a = strtok_r(row, "|\r\n", &save);
            char *b = strtok_r(NULL, "|\r\n", &save);
            char *c = strtok_r(NULL, "|\r\n", &save);
            if (!a || !b || !c) continue;
            ChatGroup *g = &groups[group_count];
            snprintf(g->name, sizeof g->name, "%s", a);
            snprintf(g->owner, sizeof g->owner, "%s", b);
            g->is_public = atoi(c) != 0;
            char *m;
            while ((m = strtok_r(NULL, "|\r\n", &save)) &&
                   g->member_count < MAX_MEMBERS)
                snprintf(g->members[g->member_count++], USER_LEN, "%s", m);
            ++group_count;
        }
        fclose(f);
    }
    f = fopen("invitations.db", "r");
    if (f) {
        while (invite_count < MAX_INVITES && fgets(row, sizeof row, f)) {
            char *a = strtok(row, "|\r\n");
            char *b = strtok(NULL, "|\r\n");
            if (a && b) {
                snprintf(invitations[invite_count].group, GROUP_LEN, "%s", a);
                snprintf(invitations[invite_count].username, USER_LEN, "%s", b);
                ++invite_count;
            }
        }
        fclose(f);
    }
}
static void timestamp(char *out, size_t size)
{
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    strftime(out, size, "%Y-%m-%d %H:%M:%S", &tm_now);
}
static void audit(const char *event)
{
    FILE *f = fopen("server_audit.log", "a");
    if (!f) return;
    char when[32]; timestamp(when, sizeof when);
    fprintf(f, "%s | %s\n", when, event);
    fclose(f);
}
static void private_history(const char *from, const char *to, const char *line)
{
    char a[USER_LEN], b[USER_LEN], path[128], when[32];
    snprintf(a, sizeof a, "%s", from);
    snprintf(b, sizeof b, "%s", to);
    if (strcmp(a, b) > 0) { char tmp[USER_LEN]; strcpy(tmp, a); strcpy(a, b); strcpy(b, tmp); }
    snprintf(path, sizeof path, "dm_%s_%s.log", a, b);
    timestamp(when, sizeof when);
    FILE *f = fopen(path, "a");
    if (f) { fprintf(f, "%s | %s", when, line); fclose(f); }
}
static void offline_store(const char *to, const char *from, const char *body)
{
    char path[96], when[32];
    snprintf(path, sizeof path, "inbox_%s.log", to);
    timestamp(when, sizeof when);
    FILE *f = fopen(path, "a");
    if (f) { fprintf(f, "%s|%s|%s\n", when, from, body); fclose(f); }
}
static void deliver_offline(Client *c)
{
    char path[96], row[LINE_LEN];
    snprintf(path, sizeof path, "inbox_%s.log", c->username);
    FILE *f = fopen(path, "r");
    if (!f) { reply(c, "Your offline inbox is empty."); return; }
    reply(c, "--- Offline messages ---");
    while (fgets(row, sizeof row, f)) {
        char *a = strtok(row, "|\r\n");
        char *b = strtok(NULL, "|\r\n");
        char *d = strtok(NULL, "\r\n");
        if (a && b && d) {
            char packet[LINE_LEN + 100];
            snprintf(packet, sizeof packet, "[OFFLINE %s from %s] %s", a, b, d);
            reply(c, packet);
        }
    }
    fclose(f);
    remove(path);
    reply(c, "--- End of inbox (messages marked delivered) ---");
}
static void group_history(const char *name, const char *line)
{
    char path[96], when[32];
    snprintf(path, sizeof path, "group_%s.log", name);
    timestamp(when, sizeof when);
    FILE *f = fopen(path, "a");
    if (f) { fprintf(f, "%s | %s", when, line); fclose(f); }
}
static void show_group_history(Client *c, const char *name)
{
    int id = find_group(name);
    if (id < 0 || !member_of(&groups[id], c->username)) {
        reply(c, "ERROR: group not found or access denied"); return;
    }
    char path[96], row[LINE_LEN];
    snprintf(path, sizeof path, "group_%s.log", name);
    FILE *f = fopen(path, "r");
    if (!f) { reply(c, "No group messages have been saved."); return; }
    reply(c, "--- Group history ---");
    while (fgets(row, sizeof row, f)) {
        row[strcspn(row, "\r\n")] = '\0';
        reply(c, row);
    }
    fclose(f);
}
static void list_online(Client *c)
{
    char out[LINE_LEN] = "Online users:";
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        if (clients[i].active && clients[i].authenticated) {
            char entry[80];
            snprintf(entry, sizeof entry, " %s(%s)", clients[i].username, clients[i].status);
            strncat(out, entry, sizeof out - strlen(out) - 1);
        }
    }
    reply(c, out);
}
static void group_send(ChatGroup *g, const char *message)
{
    for (int i = 0; i < g->member_count; ++i) {
        int id = online_index(g->members[i]);
        if (id >= 0) send_text(clients[id].fd, message);
    }
}

static void dispatch(Client *c, char *line)
{
    char *save = NULL;
    char *cmd = strtok_r(line, " \t", &save);
    if (!cmd) return;
    if (!strcmp(cmd, "/register")) {
        char *u = strtok_r(NULL, " \t", &save);
        char *p = strtok_r(NULL, " \t", &save);
        if (!u || !p || !safe_name(u, USER_LEN) || strlen(p) < 8 || strlen(p) >= PASS_LEN) {
            reply(c, "Usage: /register username password (username: letters/digits/_/-, password: 8-95 chars)");
        } else if (find_account(u) >= 0) reply(c, "ERROR: username already exists");
        else if (account_count >= MAX_USERS) reply(c, "ERROR: account capacity reached");
        else {
            Account *a = &accounts[account_count];
            strcpy(a->username, u);
            if (!password_hash(p, a->salt, a->hash)) {
                reply(c, "ERROR: password hashing failed"); return;
            }
            ++account_count; save_accounts(); audit("new account registered");
            reply(c, "Account created with PBKDF2-HMAC-SHA256 password hashing. Login now.");
        }
        return;
    }
    if (!strcmp(cmd, "/login")) {
        char *u = strtok_r(NULL, " \t", &save);
        char *p = strtok_r(NULL, " \t", &save);
        if (!u || !p) { reply(c, "Usage: /login username password"); return; }
        int id = find_account(u);
        if (c->authenticated) reply(c, "ERROR: already logged in");
        else if (id < 0 || !password_check(p, accounts[id].salt, accounts[id].hash))
            reply(c, "ERROR: invalid credentials");
        else if (online_index(u) >= 0) reply(c, "ERROR: account already online");
        else {
            strcpy(c->username, u); c->authenticated = 1; strcpy(c->status, "online");
            char msg[128]; snprintf(msg, sizeof msg, "%s signed in", u); audit(msg);
            reply(c, "Login successful. Use /help for commands.");
            deliver_offline(c);
        }
        return;
    }
    if (!strcmp(cmd, "/quit")) { reply(c, "Goodbye."); shutdown(c->fd, SHUT_RDWR); return; }
    if (!c->authenticated) { reply(c, "Please login first."); return; }

    if (!strcmp(cmd, "/help")) {
        reply(c, "USER: /users /status STATE /msg USER TEXT /inbox /history USER /block USER /unblock USER /typing USER");
        reply(c, "GROUP: /group-create NAME public|private /invite GROUP USER /join GROUP /group-add GROUP USER /group-kick GROUP USER /group-info GROUP /group-msg GROUP TEXT /group-history GROUP");
        reply(c, "OTHER: /search WORD /ping /quit");
    } else if (!strcmp(cmd, "/ping")) {
        c->last_activity = (long)time(NULL); reply(c, "PONG");
    } else if (!strcmp(cmd, "/users")) {
        list_online(c);
    } else if (!strcmp(cmd, "/status")) {
        char *state = strtok_r(NULL, " \t", &save);
        if (!state || (strcmp(state, "online") && strcmp(state, "away") && strcmp(state, "busy"))) {
            reply(c, "Usage: /status online|away|busy");
        } else { strcpy(c->status, state); reply(c, "Presence updated."); }
    } else if (!strcmp(cmd, "/msg")) {
        char *to = strtok_r(NULL, " \t", &save);
        char *body = save ? save : "";
        while (*body == ' ' || *body == '\t') ++body;
        if (!to || !*body || find_account(to) < 0) { reply(c, "Usage: /msg USER message (recipient must exist)"); return; }
        if (is_blocked(to, c->username)) { reply(c, "Message not delivered: recipient has blocked you."); return; }
        char packet[LINE_LEN + 100];
        snprintf(packet, sizeof packet, "[DM from %s] %s\n", c->username, body);
        int target = online_index(to);
        if (target >= 0) { send_text(clients[target].fd, packet); reply(c, "Message delivered to online user."); }
        else { offline_store(to, c->username, body); reply(c, "Recipient is offline. Message saved to their inbox."); }
        private_history(c->username, to, packet);
    } else if (!strcmp(cmd, "/inbox")) {
        deliver_offline(c);
    } else if (!strcmp(cmd, "/history")) {
        char *other = strtok_r(NULL, " \t", &save);
        if (!other || find_account(other) < 0) { reply(c, "Usage: /history USER"); return; }
        char a[USER_LEN], b[USER_LEN], path[128], row[LINE_LEN];
        strcpy(a, c->username); strcpy(b, other);
        if (strcmp(a, b) > 0) { char t[USER_LEN]; strcpy(t, a); strcpy(a, b); strcpy(b, t); }
        snprintf(path, sizeof path, "dm_%s_%s.log", a, b);
        FILE *f = fopen(path, "r");
        if (!f) { reply(c, "No conversation history."); return; }
        reply(c, "--- Conversation history ---");
        while (fgets(row, sizeof row, f)) { row[strcspn(row, "\r\n")] = 0; reply(c, row); }
        fclose(f);
    } else if (!strcmp(cmd, "/block") || !strcmp(cmd, "/unblock")) {
        char *other = strtok_r(NULL, " \t", &save);
        if (!other || find_account(other) < 0 || !strcmp(other, c->username)) {
            reply(c, "Usage: /block USER or /unblock USER"); return;
        }
        FILE *f = fopen("blocks.db", "r");
        char pairs[1000][2][USER_LEN]; int count = 0, found = 0;
        if (f) {
            char x[USER_LEN], y[USER_LEN];
            while (count < 1000 && fscanf(f, "%31s %31s", x, y) == 2) {
                if (!strcmp(x, c->username) && !strcmp(y, other)) { found = 1; continue; }
                strcpy(pairs[count][0], x); strcpy(pairs[count][1], y); ++count;
            }
            fclose(f);
        }
        int adding = !strcmp(cmd, "/block");
        if (adding && !found && count < 1000) {
            strcpy(pairs[count][0], c->username); strcpy(pairs[count][1], other); ++count;
        }
        f = fopen("blocks.db", "w");
        if (f) {
            for (int i = 0; i < count; ++i) fprintf(f, "%s %s\n", pairs[i][0], pairs[i][1]);
            fclose(f);
        }
        reply(c, adding ? "User blocked." : "User unblocked.");
    } else if (!strcmp(cmd, "/typing")) {
        char *to = strtok_r(NULL, " \t", &save);
        int id = to ? online_index(to) : -1;
        if (id >= 0 && !is_blocked(to, c->username)) {
            char msg[128]; snprintf(msg, sizeof msg, "NOTICE: %s is typing...\n", c->username);
            send_text(clients[id].fd, msg); reply(c, "Typing notification sent.");
        } else reply(c, "Recipient is not available.");
    } else if (!strcmp(cmd, "/group-create")) {
        char *name = strtok_r(NULL, " \t", &save);
        char *visibility = strtok_r(NULL, " \t", &save);
        if (!name || !safe_name(name, GROUP_LEN) || !visibility ||
            (strcmp(visibility, "public") && strcmp(visibility, "private"))) {
            reply(c, "Usage: /group-create NAME public|private"); return;
        }
        if (find_group(name) >= 0 || group_count >= MAX_GROUPS) { reply(c, "Group exists or group capacity reached."); return; }
        ChatGroup *g = &groups[group_count++];
        strcpy(g->name, name); strcpy(g->owner, c->username);
        g->is_public = !strcmp(visibility, "public");
        strcpy(g->members[0], c->username); g->member_count = 1;
        save_groups(); reply(c, "Group created. You are owner and administrator.");
    } else if (!strcmp(cmd, "/invite")) {
        char *name = strtok_r(NULL, " \t", &save);
        char *user = strtok_r(NULL, " \t", &save);
        int id = name ? find_group(name) : -1;
        if (id < 0 || !user) { reply(c, "Usage: /invite GROUP USER"); return; }
        ChatGroup *g = &groups[id];
        if (strcmp(g->owner, c->username)) reply(c, "Only group owner can invite users.");
        else if (find_account(user) < 0) reply(c, "Unknown account.");
        else if (member_of(g, user)) reply(c, "User is already a member.");
        else if (invite_index(name, user) >= 0) reply(c, "Invitation already pending.");
        else if (invite_count >= MAX_INVITES) reply(c, "Invitation capacity reached.");
        else {
            strcpy(invitations[invite_count].group, name);
            strcpy(invitations[invite_count++].username, user);
            save_invites();
            int online = online_index(user);
            if (online >= 0) {
                char note[128]; snprintf(note, sizeof note, "INVITATION: /join %s\n", name);
                send_text(clients[online].fd, note);
            }
            reply(c, "Invitation saved. User can accept with /join GROUP.");
        }
    } else if (!strcmp(cmd, "/join")) {
        char *name = strtok_r(NULL, " \t", &save);
        int id = name ? find_group(name) : -1;
        if (id < 0) reply(c, "Group not found.");
        else if (member_of(&groups[id], c->username)) reply(c, "Already a member.");
        else if (!groups[id].is_public && invite_index(name, c->username) < 0)
            reply(c, "Private group requires an invitation.");
        else if (groups[id].member_count >= MAX_MEMBERS) reply(c, "Group is full.");
        else {
            strcpy(groups[id].members[groups[id].member_count++], c->username);
            remove_invite(invite_index(name, c->username));
            save_groups(); save_invites(); reply(c, "You joined the group.");
        }
    } else if (!strcmp(cmd, "/group-add") || !strcmp(cmd, "/group-kick")) {
        char *name = strtok_r(NULL, " \t", &save);
        char *user = strtok_r(NULL, " \t", &save);
        int id = name ? find_group(name) : -1;
        if (id < 0 || !user) { reply(c, "Usage: /group-add GROUP USER or /group-kick GROUP USER"); return; }
        ChatGroup *g = &groups[id];
        if (strcmp(g->owner, c->username)) { reply(c, "Only group owner can manage membership."); return; }
        if (!strcmp(cmd, "/group-add")) {
            if (find_account(user) < 0 || member_of(g, user) || g->member_count >= MAX_MEMBERS) {
                reply(c, "Cannot add user: check account, membership and capacity."); return;
            }
            strcpy(g->members[g->member_count++], user);
        } else {
            if (!strcmp(user, g->owner)) { reply(c, "Owner cannot be removed."); return; }
            int pos = -1;
            for (int i = 0; i < g->member_count; ++i)
                if (!strcmp(g->members[i], user)) { pos = i; break; }
            if (pos < 0) { reply(c, "User is not a member."); return; }
            for (int i = pos; i < g->member_count - 1; ++i) strcpy(g->members[i], g->members[i + 1]);
            --g->member_count;
        }
        save_groups(); reply(c, "Group membership updated.");
    } else if (!strcmp(cmd, "/group-info")) {
        char *name = strtok_r(NULL, " \t", &save);
        int id = name ? find_group(name) : -1;
        if (id < 0 || (!groups[id].is_public && !member_of(&groups[id], c->username))) {
            reply(c, "Group not found or access denied."); return;
        }
        ChatGroup *g = &groups[id];
        char out[LINE_LEN];
        snprintf(out, sizeof out, "Group=%s | owner=%s | visibility=%s | members:",
                 g->name, g->owner, g->is_public ? "public" : "private");
        for (int i = 0; i < g->member_count; ++i) {
            strncat(out, " ", sizeof out - strlen(out) - 1);
            strncat(out, g->members[i], sizeof out - strlen(out) - 1);
        }
        reply(c, out);
    } else if (!strcmp(cmd, "/group-msg")) {
        char *name = strtok_r(NULL, " \t", &save);
        char *body = save ? save : "";
        while (*body == ' ' || *body == '\t') ++body;
        int id = name ? find_group(name) : -1;
        if (id < 0 || !*body) { reply(c, "Usage: /group-msg GROUP message"); return; }
        if (!member_of(&groups[id], c->username)) { reply(c, "Not a group member."); return; }
        char packet[LINE_LEN + 100];
        snprintf(packet, sizeof packet, "[%s] %s: %s\n", name, c->username, body);
        group_history(name, packet); group_send(&groups[id], packet);
    } else if (!strcmp(cmd, "/group-history")) {
        char *name = strtok_r(NULL, " \t", &save);
        if (!name) reply(c, "Usage: /group-history GROUP");
        else show_group_history(c, name);
    } else if (!strcmp(cmd, "/search")) {
        char *word = strtok_r(NULL, " \t", &save);
        if (!word) { reply(c, "Usage: /search keyword"); return; }
        int hits = 0; char row[LINE_LEN];
        FILE *f = fopen("server_audit.log", "r");
        if (f) {
            while (fgets(row, sizeof row, f))
                if (strstr(row, word)) { row[strcspn(row, "\r\n")] = 0; reply(c, row); ++hits; }
            fclose(f);
        }
        if (!hits) reply(c, "No matching audit entries. (Search covers server activity log.)");
    } else {
        reply(c, "Unknown command. Use /help.");
    }
}

static void disconnect_client(int index)
{
    if (!clients[index].active) return;
    if (clients[index].authenticated) {
        char event[100]; snprintf(event, sizeof event, "%s disconnected", clients[index].username);
        audit(event);
    }
    close(clients[index].fd);
    memset(&clients[index], 0, sizeof clients[index]);
    clients[index].fd = -1;
}
static void accept_client(void)
{
    int fd = accept(listener_fd, NULL, NULL);
    if (fd < 0) { if (errno != EINTR) perror("accept"); return; }
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        if (!clients[i].active) {
            memset(&clients[i], 0, sizeof clients[i]);
            clients[i].fd = fd; clients[i].active = 1;
            clients[i].last_activity = (long)time(NULL);
            reply(&clients[i], "Connected to Advanced Chat Hub. Register or login.");
            return;
        }
    }
    send_text(fd, "Server capacity reached.\n"); close(fd);
}
static void receive_client(int index)
{
    Client *c = &clients[index];
    char chunk[512];
    ssize_t n = recv(c->fd, chunk, sizeof chunk, 0);
    if (n <= 0) { disconnect_client(index); return; }
    c->last_activity = (long)time(NULL);
    for (ssize_t i = 0; i < n; ++i) {
        if (chunk[i] == '\n') {
            c->input[c->input_used] = '\0';
            dispatch(c, c->input);
            c->input_used = 0;
            if (!c->active) return;
        } else if (chunk[i] != '\r') {
            if (c->input_used < INPUT_CAP - 1) c->input[c->input_used++] = chunk[i];
            else { reply(c, "ERROR: input line too long"); c->input_used = 0; }
        }
    }
}
static void admin_command(char *line)
{
    line[strcspn(line, "\r\n")] = 0;
    if (!strcmp(line, "stats")) {
        int connected = 0, logged = 0;
        for (int i = 0; i < MAX_CLIENTS; ++i) {
            if (clients[i].active) ++connected;
            if (clients[i].active && clients[i].authenticated) ++logged;
        }
        printf("[ADMIN] connections=%d logged-in=%d accounts=%d groups=%d invitations=%d\n",
               connected, logged, account_count, group_count, invite_count);
    } else if (!strncmp(line, "broadcast ", 10)) {
        char packet[LINE_LEN + 32];
        snprintf(packet, sizeof packet, "[SERVER ANNOUNCEMENT] %s\n", line + 10);
        for (int i = 0; i < MAX_CLIENTS; ++i)
            if (clients[i].active && clients[i].authenticated) send_text(clients[i].fd, packet);
        puts("[ADMIN] announcement sent");
    } else if (!strncmp(line, "kick ", 5)) {
        int id = online_index(line + 5);
        if (id >= 0) { reply(&clients[id], "Disconnected by server administrator."); disconnect_client(id); }
        else puts("[ADMIN] user is not online");
    } else if (!strcmp(line, "help")) {
        puts("Admin commands: stats | broadcast MESSAGE | kick USER | shutdown");
    } else if (!strcmp(line, "shutdown")) {
        shutting_down = 1;
    } else if (*line) {
        puts("Unknown admin command. Type help.");
    }
}
int main(int argc, char **argv)
{
    int port = argc > 1 ? atoi(argv[1]) : SERVER_PORT;
    if (port < 1 || port > 65535) { fprintf(stderr, "Invalid port\n"); return 1; }
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < MAX_CLIENTS; ++i) clients[i].fd = -1;
    load_data();

    listener_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listener_fd < 0) { perror("socket"); return 1; }
    int yes = 1; setsockopt(listener_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((unsigned short)port);
    if (bind(listener_fd, (struct sockaddr *)&address, sizeof address) < 0 ||
        listen(listener_fd, MAX_CLIENTS) < 0) { perror("bind/listen"); close(listener_fd); return 1; }

    printf("Advanced Chat Hub listening on TCP %d\n", port);
    puts("Admin console: type help for commands.");
    while (!shutting_down) {
        struct pollfd fds[WATCH_MAX];
        int map[WATCH_MAX];
        nfds_t count = 0;
        fds[count] = (struct pollfd){ .fd = listener_fd, .events = POLLIN };
        map[count++] = -1;
        fds[count] = (struct pollfd){ .fd = STDIN_FILENO, .events = POLLIN };
        map[count++] = -2;
        for (int i = 0; i < MAX_CLIENTS; ++i) if (clients[i].active) {
            fds[count] = (struct pollfd){ .fd = clients[i].fd, .events = POLLIN };
            map[count++] = i;
        }
        int ready = poll(fds, count, 1000);
        if (ready < 0) { if (errno == EINTR) continue; perror("poll"); break; }
        for (nfds_t j = 0; j < count; ++j) {
            if (!fds[j].revents) continue;
            if (map[j] == -1 && (fds[j].revents & POLLIN)) accept_client();
            else if (map[j] == -2 && (fds[j].revents & POLLIN)) {
                char line[LINE_LEN];
                if (fgets(line, sizeof line, stdin)) admin_command(line);
            } else if (map[j] >= 0) {
                int id = map[j];
                if (fds[j].revents & (POLLERR | POLLHUP | POLLNVAL)) disconnect_client(id);
                else if (fds[j].revents & POLLIN) receive_client(id);
            }
        }
        long now = (long)time(NULL);
        for (int i = 0; i < MAX_CLIENTS; ++i)
            if (clients[i].active && now - clients[i].last_activity > 180)
                disconnect_client(i);
    }
    for (int i = 0; i < MAX_CLIENTS; ++i) if (clients[i].active) disconnect_client(i);
    close(listener_fd);
    puts("Chat Hub stopped.");
    return 0;
}
