# Advanced Chat Messenger – C / Linux

## Architecture
- Central TCP server using `poll()` to monitor many client sockets in one event loop.
- Client uses a receiver thread plus a heartbeat thread.
- Passwords are stored as PBKDF2-HMAC-SHA256 hashes with random salts (OpenSSL).
- Persistent account, group, invitation, block, inbox, direct-history, group-history and audit files.

## Build
Requires GCC, POSIX/Linux sockets and OpenSSL development headers/libraries.
```bash
make clean
make
```

## Run
Server:
```bash
./chat_server
# Optional port:
./chat_server 5050
```
Client (same machine):
```bash
./chat_client 127.0.0.1
```
Client (another machine):
```bash
./chat_client SERVER_LAN_IP 5050
```
Open TCP port 5050 on the server firewall for LAN testing.

## Commands

### Accounts and presence
```text
/register jagan StrongPass123
/login jagan StrongPass123
/users
/status away
/status busy
/status online
```
Passwords must be at least 8 characters. Usernames may contain letters, digits, `_` and `-`.

### Private messaging
```text
/msg ravi Hello Ravi
/inbox
/history ravi
/typing ravi
/block ravi
/unblock ravi
```
Messages to offline users are stored in their inbox and delivered at next login. Direct conversations are appended to a per-conversation history file.

### Groups
```text
/group-create team public
/group-create private_team private
/invite private_team ravi
/join private_team
/group-add team ravi
/group-kick team ravi
/group-info team
/group-msg team Hello team
/group-history team
```
Public groups can be joined directly. Private groups require an invitation. The creator is the group owner and can manage membership.

### Server console
Run these in the server terminal:
```text
help
stats
broadcast Server maintenance at 8 PM
kick ravi
shutdown
```

## Runtime data files
- `accounts.db`: salted password hashes
- `groups.db`: group owner, visibility and membership
- `invitations.db`: pending invitations
- `blocks.db`: user block relationships
- `inbox_USERNAME.log`: offline private messages
- `dm_USER1_USER2.log`: direct conversation history
- `group_GROUP.log`: group message history
- `server_audit.log`: server account/audit events

Keep these files in the same directory as the server executable. Back them up before deleting or modifying them.

## Limits and behavior
- Up to 64 simultaneous client connections, 300 accounts, 80 groups, 40 members per group and 500 pending invitations.
- Idle connections are disconnected after 180 seconds without activity. The client sends `/ping` every 25 seconds.
- Private messages are stored for offline users. Group messages are currently stored in group history but are delivered live only to online group members.
- The `/search` command searches server audit entries, not private conversation contents.
- `/typing USER` sends a typing notification manually; it is not automatic keystroke detection.

## Security notes
This POC hashes passwords with PBKDF2-HMAC-SHA256 and random salts. However, TCP payloads are not encrypted; add TLS before using outside a trusted lab network. The file-based storage is intended for a small demonstration and does not provide database transactions, concurrent multi-process safety, or tamper resistance. Do not use real passwords or expose this version directly to the public internet.
