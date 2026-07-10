<div align="center">

# 💬 MyCord

### A deployable terminal chat system written in pure C.
**POSIX sockets. pthreads. One custom binary protocol. Zero dependencies.**

Real-time multi-user chat over raw TCP — no frameworks, no runtime, just a socket, a packed struct, and a couple of threads. Comes with a full server, a client with an optional full-screen TUI, and in-chat slash commands.

```bash
make && ./server --port 8080
```

[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](https://github.com/YOUR_USERNAME/mycord/blob/main/LICENSE) [![C](https://img.shields.io/badge/language-C%20(gnu11)-blue.svg)](https://en.wikipedia.org/wiki/C11_(C_standard_revision)) [![pthreads](https://img.shields.io/badge/concurrency-pthreads-orange.svg)](https://man7.org/linux/man-pages/man7/pthreads.7.html) [![Docker](https://img.shields.io/badge/deploy-docker-2496ED.svg)](https://www.docker.com/) [![Stars](https://img.shields.io/github/stars/YOUR_USERNAME/mycord?style=flat&color=yellow)](https://github.com/YOUR_USERNAME/mycord/stargazers)

**⭐ Star this repo if you like chat apps with no dependencies ✈️**

<br/>

![MyCord TUI showing colored usernames, timestamps, and a live multi-user conversation](screenshots/client-tui.png)

<sub><em>Two clients connected to the same server, chatting live in the TUI.</em></sub>

</div>

---

> **Try these the second you build it** — run the server, then open a couple of client terminals:
>
> - 💬 *`./client --tui`* → full-screen colored chat with live scrolling and a background receive thread
> - 👥 *`/users`* → ask the server who else is online right now
> - ✍️ *`/nick newname`* → rename yourself mid-session, broadcast to everyone
> - 🐳 *`docker build -t mycord-server . && docker run -p 8080:8080 mycord-server`* → same server, deployed anywhere

---

## What is this?

MyCord is a **client-server chat system**, not a chat *library* — you get an actual server binary you deploy once, and a client binary anyone on the network can run to join.

There's no JSON, no HTTP, no message queue. Every packet is a fixed-size, packed C struct sent straight over a TCP socket, defined once in `common.h` so the client and server can never drift out of sync on wire format.

**You run the server once. Everyone else just runs the client and connects.**

> *`./server --port 8080`* then, from any machine that can reach it: *`./client --ip SERVER_IP --port 8080 --tui`*
> → Real-time broadcast chat, join/leave notices, live user list, renaming, all in one binary with no install step beyond `make`.

---

## What can it do?

<details>
<summary><strong>💬 Chat</strong></summary>

- Real-time multi-user broadcast over TCP
- Server relays every message to all connected clients, including the sender, so every client's view stays consistent
- Timestamped messages (server-stamped, sent in network byte order)
- Message validation on both client and server — length-checked and printable-character-only
- System messages for join, leave, disconnect, and server-full events

</details>

<details>
<summary><strong>🖥️ Terminal UI (<code>--tui</code>)</strong></summary>

- Full-screen interactive chat interface built directly on `termios` raw mode — no ncurses dependency
- Colored usernames (yours vs. others get different colors), ANSI-styled system messages
- Arrow-key scrolling back through message history
- Live message counter and scroll position in the header
- Clean Ctrl+C exit that restores your terminal settings

</details>

<details>
<summary><strong>⌨️ Slash commands</strong></summary>

Work identically in normal mode and `--tui` mode:

- `/help` — list available commands
- `/quit` — log out and disconnect cleanly
- `/clear` — clear the local chat window
- `/users` — round-trips to the server for the live online user list
- `/nick NAME` — rename yourself for the rest of the session; broadcasts a system notice to everyone

</details>

<details>
<summary><strong>🔌 Protocol</strong></summary>

- One shared `message_t` struct in `common.h` — client and server compile against the same definition, so there's no protocol drift to debug
- Fixed-size, `__attribute__((packed))` layout; all multi-byte integers sent via `htonl`/`ntohl`
- Simple enum-tagged message types (see table below) instead of a text/JSON protocol

</details>

<details>
<summary><strong>🧵 Concurrency</strong></summary>

- Server: one detached `pthread` per connected client, a mutex-guarded client table (default cap: 64)
- Client: a background receive thread so incoming messages render while you're still typing
- Server broadcast holds the client-table lock only for the duration of the send loop — no per-message global lock across the whole session

</details>

<details>
<summary><strong>🐳 Deployment</strong></summary>

- `Makefile` builds both binaries with `gcc -Wall -Wextra -pthread -std=gnu11`
- `Dockerfile` builds and runs just the server (`gcc:13` base image)
- Deploys to any Linux VPS — EC2, a DigitalOcean droplet, a Raspberry Pi — same binary, same protocol

</details>

---

## Message protocol

| Type | Value | Direction | Purpose |
|------|-------|-----------|---------|
| `MSG_LOGIN` | 0 | client → server | Announce a new session with a username |
| `MSG_LOGOUT` | 1 | client → server | Graceful disconnect request |
| `MSG_MESSAGE_SEND` | 2 | client → server | Chat message to relay |
| `MSG_MESSAGE_RECV` | 10 | server → client | Broadcasted chat message, stamped with sender + time |
| `MSG_DISCONNECT` | 12 | server → client | Server is dropping this client (full, shutting down, etc.) |
| `MSG_SYSTEM` | 13 | server → client | Join/leave/rename notices, `/users` responses |
| `MSG_USERS_REQUEST` | 20 | client → server | Ask for the current online user list |
| `MSG_NICK` | 21 | client → server | Request a username change |

```c
#define USERNAME_LEN 32
#define MESSAGE_LEN  1024
#define MAX_CLIENTS  64

typedef struct __attribute__((packed)) Message {
    uint32_t type;
    uint32_t timestamp;
    char username[USERNAME_LEN];
    char message[MESSAGE_LEN];
} message_t;
```

---

## Requirements

```text
gcc
make
pthread support
Linux/macOS terminal
```

macOS:

```bash
xcode-select --install
```

Ubuntu/Debian:

```bash
sudo apt update && sudo apt install build-essential -y
```

---

## Setup

```bash
make              # builds ./client and ./server
./server --port 8080
```

In another terminal:

```bash
./client --ip 127.0.0.1 --port 8080 --tui
```

Open more terminals and run the client again to simulate more users. `make clean` removes both binaries.

### Client options

```text
--ip IP         Server IP address. Default: 127.0.0.1
--port PORT     Server port. Default: 8080
--tui           Enable interactive terminal UI
--quiet         Reduce normal output
-h, --help      Show help message
```

### Server options

```text
--port PORT     Port to listen on. Default: 8080
-h, --help      Show help message
```

---

## Cloud deployment (Docker)

The included `Dockerfile` lets you host the server anywhere, so people don't need to be on your local network to chat — just able to reach the host.

**You do not need this for local testing.** `make && ./server` is enough on one machine.

```bash
docker build -t mycord-server .
docker run -p 8080:8080 mycord-server
```

On a VPS (EC2, DigitalOcean, etc.):

```bash
sudo apt update && sudo apt install docker.io git -y
sudo systemctl enable --now docker

git clone https://github.com/YOUR_USERNAME/mycord.git
cd mycord
sudo docker build -t mycord-server .
sudo docker run -d -p 8080:8080 --name mycord mycord-server
```

Then from any client machine:

```bash
./client --ip SERVER_PUBLIC_IP --port 8080 --tui
```

---

## Honest limitations

**No encryption.** This is plain TCP — traffic is readable by anything on the path between client and server. Don't use it for anything sensitive as-is.

**No authentication.** Anyone who can reach the port and knows the protocol can connect and pick any username. There's no password, token, or identity check.

**No persistence.** Chat history lives only in each client's in-memory buffer for the session. Nothing is written to disk; a server restart drops all history.

**Single room.** Every connected client is in the same broadcast group — there's no concept of channels or private messages yet.

**`MAX_CLIENTS` is a hard cap (64).** Past that, new connections get a polite `MSG_DISCONNECT` and are closed — the server doesn't queue them.

---

## Future improvements

```text
- TLS encryption
- Authentication / passwords
- Multiple chat rooms
- Private messages (/dm)
- Persistent history (SQLite)
- Reconnect support
- WebSocket bridge for browser clients
- React frontend version
```

---

## Development

```bash
make clean && make        # rebuild from scratch
gcc -Wall -Wextra -pthread -std=gnu11 -fsanitize=address,undefined client.c -o client   # debug build
```

**Project layout:**

```text
mycord/
├── client.c        # Terminal chat client (normal + --tui modes)
├── server.c        # TCP chat server
├── common.h        # Shared protocol — the single source of truth for the wire format
├── Makefile
├── Dockerfile
├── README.md
├── .gitignore
└── screenshots/
```

**Adding a new command:**
1. Add a new `enum message_type` value in `common.h` if it needs a server round-trip
2. Handle it in `client_thread()` in `server.c`
3. Handle the local `/command` in `send_command()` in `client.c`
4. Rebuild both binaries — they share `common.h`, so there's nothing else to keep in sync

---

## Portfolio summary

MyCord demonstrates low-level systems programming: raw socket programming, multithreading with mutex-guarded shared state, custom binary protocol design, terminal control via `termios`, and real-time client-server communication — no frameworks, no external libraries.

**Resume bullet:**
Built MyCord, a deployable C-based client-server chat system using POSIX sockets, pthreads, and a custom binary protocol, supporting real-time multi-user broadcasting, in-chat slash commands, clean shutdown handling, message validation, and an interactive raw-terminal UI.

---

## License

MIT
