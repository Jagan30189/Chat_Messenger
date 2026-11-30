# Chat Messenger – Event-driven TCP implementation

## Project design
This version uses a central TCP server with an event loop based on `poll()`.
The server watches the listening socket and all connected client sockets in one
loop. It does not create one server thread for every client. The terminal client
uses one receiver thread so incoming messages can appear while the user types.

## Build on Linux
```bash
make
```

## Start the server
```bash
./chat_server
# Optional custom port:
./chat_server 5050
```

## Connect clients
On the same computer:
```bash
./chat_client 127.0.0.1
```
On another computer, use the server machine's LAN IPv4 address:
```bash
./chat_client 192.168.1.10 5050
```
Ensure TCP port 5050 is allowed by the server firewall.

## Commands
```text
/register jagan pass123
/login jagan pass123
/users
/msg ravi Hello Ravi
/room project
/invite project ravi
/join project
/say project Hello team
/history project
/status
/help
/quit
```

Only a room owner can invite. `/join ROOM` succeeds only when that account has
a pending invitation. Group messages are saved with timestamps in `messages.log`.

## Files created at runtime
- `accounts.db` – registered accounts
- `rooms.db` – room owners and members
- `messages.log` – group communication history

## Limits
40 simultaneous connections, 100 accounts, 40 rooms, 20 members per room,
and 200 pending invitations per server run.

## Security and scope
This is a networking POC, not production chat software. Passwords are stored
as plain text and TCP traffic is not encrypted. Use test credentials only on a
trusted lab network. For production, add TLS, salted password hashing, stronger
input validation, rate limiting, durable invitation storage, and safer database
transactions. Private messages are delivered only if the recipient is online.
