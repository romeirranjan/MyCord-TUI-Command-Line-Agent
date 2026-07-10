#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <ctype.h>
#include <pthread.h>
#include <signal.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>

#include "common.h"

typedef struct {
    int fd;
    char username[USERNAME_LEN];
    struct sockaddr_in addr;
    bool in_use;
    pthread_t tid;
} client_t;

static client_t clients[MAX_CLIENTS];
static pthread_mutex_t clients_lock = PTHREAD_MUTEX_INITIALIZER;
static int listen_fd = -1;
static volatile sig_atomic_t server_running = 1;

/*
* Purpose: print usage information for the server binary
* Parameters: prog
* Returns: void
*/
static void print_help(const char *prog) {
    printf("Usage: %s [-h] [--port PORT]\n", prog);
    printf("\noptions:\n");
    printf("  --port PORT   port to listen on (default: 8080)\n");
    printf("  -h, --help    show this help message\n");
}

/*
* Purpose: write the full contents of a packet to a socket, retrying on partial writes
* Parameters: fd, pkt
* Returns: 0 on success, -1 on error
*/
static int send_full(int fd, const message_t *pkt) {
    const char *buf = (const char *)pkt;
    size_t left = sizeof(message_t);
    while (left > 0) {
        ssize_t n = write(fd, buf, left);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            return -1;
        }
        buf += n;
        left -= (size_t)n;
    }
    return 0;
}

/*
* Purpose: read exactly sizeof(message_t) bytes from a client socket
* Parameters: fd, pkt
* Returns: 1 on success, 0 on clean disconnect, -1 on error
*/
static int recv_full(int fd, message_t *pkt) {
    char *buf = (char *)pkt;
    size_t left = sizeof(message_t);
    while (left > 0) {
        ssize_t n = read(fd, buf, left);
        if (n == 0) {
            return 0;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        buf += n;
        left -= (size_t)n;
    }
    return 1;
}

/*
* Purpose: build a system-style packet (SYSTEM/DISCONNECT) with a text payload
* Parameters: pkt, type, text
* Returns: void
*/
static void build_system_packet(message_t *pkt, enum message_type type, const char *text) {
    memset(pkt, 0, sizeof(*pkt));
    pkt->type = htonl(type);
    pkt->timestamp = htonl((uint32_t)time(NULL));
    strncpy(pkt->message, text, MESSAGE_LEN - 1);
}

/*
* Purpose: send a message to every connected client except an optional excluded fd
* Parameters: pkt, exclude_fd
* Returns: void
*/
static void broadcast(const message_t *pkt, int exclude_fd) {
    pthread_mutex_lock(&clients_lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].in_use && clients[i].fd != exclude_fd) {
            if (send_full(clients[i].fd, pkt) < 0) {
                /* Best-effort broadcast; a failed send here will surface
                   later when that client's own recv loop errors out. */
            }
        }
    }
    pthread_mutex_unlock(&clients_lock);
}

/*
* Purpose: send a system packet directly to a single client fd
* Parameters: fd, text
* Returns: void
*/
static void send_system_to(int fd, const char *text) {
    message_t pkt;
    build_system_packet(&pkt, MSG_SYSTEM, text);
    send_full(fd, &pkt);
}

/*
* Purpose: count how many client slots are currently occupied
* Parameters: none
* Returns: number of connected clients
*/
static int count_clients(void) {
    int n = 0;
    pthread_mutex_lock(&clients_lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].in_use) {
            n++;
        }
    }
    pthread_mutex_unlock(&clients_lock);
    return n;
}

/*
* Purpose: reserve a free client slot for a newly accepted connection
* Parameters: fd, addr
* Returns: index of reserved slot, or -1 if the server is full
*/
static int reserve_slot(int fd, struct sockaddr_in addr) {
    pthread_mutex_lock(&clients_lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (!clients[i].in_use) {
            clients[i].in_use = true;
            clients[i].fd = fd;
            clients[i].addr = addr;
            clients[i].username[0] = '\0';
            pthread_mutex_unlock(&clients_lock);
            return i;
        }
    }
    pthread_mutex_unlock(&clients_lock);
    return -1;
}

/*
* Purpose: free a client slot when a connection ends
* Parameters: idx
* Returns: void
*/
static void release_slot(int idx) {
    pthread_mutex_lock(&clients_lock);
    clients[idx].in_use = false;
    clients[idx].fd = -1;
    clients[idx].username[0] = '\0';
    pthread_mutex_unlock(&clients_lock);
}

/*
* Purpose: build a space-separated list of every currently connected username
* Parameters: out, out_len
* Returns: void
*/
static void build_user_list(char *out, size_t out_len) {
    out[0] = '\0';
    pthread_mutex_lock(&clients_lock);
    size_t used = 0;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].in_use && clients[i].username[0] != '\0') {
            int n = snprintf(out + used, out_len - used, "%s%s",
                              (used == 0) ? "" : ", ", clients[i].username);
            if (n < 0 || (size_t)n >= out_len - used) {
                break;
            }
            used += (size_t)n;
        }
    }
    pthread_mutex_unlock(&clients_lock);
    if (out[0] == '\0') {
        strncpy(out, "(no users online)", out_len - 1);
    }
}

/*
* Purpose: rename a client's stored username, keeping it unique-ish and printable
* Parameters: idx, new_name
* Returns: void
*/
static void set_username(int idx, const char *new_name) {
    pthread_mutex_lock(&clients_lock);
    strncpy(clients[idx].username, new_name, USERNAME_LEN - 1);
    clients[idx].username[USERNAME_LEN - 1] = '\0';
    pthread_mutex_unlock(&clients_lock);
}

/*
* Purpose: validate that a chat message body is non-empty, bounded, and printable
* Parameters: msg
* Returns: 1 if valid, 0 otherwise
*/
static int validate_message(const char *msg) {
    size_t len = strnlen(msg, MESSAGE_LEN);
    if (len == 0 || len >= MESSAGE_LEN) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        if (!isprint((unsigned char)msg[i]) && msg[i] != '\0') {
            return 0;
        }
    }
    return 1;
}

/*
* Purpose: per-connection thread handling login, message relay, and cleanup for one client
* Parameters: arg (heap-allocated int* holding the client slot index, freed here)
* Returns: NULL
*/
static void *client_thread(void *arg) {
    int idx = *(int *)arg;
    free(arg);
    int fd = clients[idx].fd;
    message_t pkt;
    char joined_msg[USERNAME_LEN + 64];

    /* First packet from a well-behaved client should be MSG_LOGIN. */
    if (recv_full(fd, &pkt) != 1) {
        close(fd);
        release_slot(idx);
        return NULL;
    }

    if (ntohl(pkt.type) == MSG_LOGIN && pkt.username[0] != '\0') {
        set_username(idx, pkt.username);
    } else {
        set_username(idx, "anonymous");
    }

    char uname[USERNAME_LEN];
    pthread_mutex_lock(&clients_lock);
    strncpy(uname, clients[idx].username, USERNAME_LEN - 1);
    uname[USERNAME_LEN - 1] = '\0';
    pthread_mutex_unlock(&clients_lock);

    printf("[+] %s connected (%s:%d) — %d online\n",
           uname, inet_ntoa(clients[idx].addr.sin_addr),
           ntohs(clients[idx].addr.sin_port), count_clients());

    snprintf(joined_msg, sizeof(joined_msg), "%s joined the chat", uname);
    message_t sys_pkt;
    build_system_packet(&sys_pkt, MSG_SYSTEM, joined_msg);
    broadcast(&sys_pkt, fd);

    while (server_running) {
        int rc = recv_full(fd, &pkt);
        if (rc <= 0) {
            break;
        }

        uint32_t type = ntohl(pkt.type);

        if (type == MSG_LOGOUT) {
            break;
        } else if (type == MSG_MESSAGE_SEND) {
            if (!validate_message(pkt.message)) {
                continue;
            }
            message_t out;
            memset(&out, 0, sizeof(out));
            out.type = htonl(MSG_MESSAGE_RECV);
            out.timestamp = htonl((uint32_t)time(NULL));
            pthread_mutex_lock(&clients_lock);
            strncpy(out.username, clients[idx].username, USERNAME_LEN - 1);
            pthread_mutex_unlock(&clients_lock);
            strncpy(out.message, pkt.message, MESSAGE_LEN - 1);
            broadcast(&out, -1); /* echo to sender too, so multi-client UIs stay in sync */
        } else if (type == MSG_USERS_REQUEST) {
            char list[512];
            build_user_list(list, sizeof(list));
            char text[600];
            snprintf(text, sizeof(text), "Online (%d): %s", count_clients(), list);
            send_system_to(fd, text);
        } else if (type == MSG_NICK) {
            if (pkt.message[0] == '\0') {
                continue;
            }
            char old_name[USERNAME_LEN];
            pthread_mutex_lock(&clients_lock);
            strncpy(old_name, clients[idx].username, USERNAME_LEN - 1);
            old_name[USERNAME_LEN - 1] = '\0';
            pthread_mutex_unlock(&clients_lock);

            char new_name[USERNAME_LEN];
            strncpy(new_name, pkt.message, USERNAME_LEN - 1);
            new_name[USERNAME_LEN - 1] = '\0';
            set_username(idx, new_name);

            char note[USERNAME_LEN * 2 + 32];
            snprintf(note, sizeof(note), "%s is now known as %s", old_name, new_name);
            build_system_packet(&sys_pkt, MSG_SYSTEM, note);
            broadcast(&sys_pkt, -1);
        }
    }

    pthread_mutex_lock(&clients_lock);
    strncpy(uname, clients[idx].username, USERNAME_LEN - 1);
    uname[USERNAME_LEN - 1] = '\0';
    pthread_mutex_unlock(&clients_lock);

    close(fd);
    release_slot(idx);

    printf("[-] %s disconnected — %d online\n", uname, count_clients());

    char left_msg[USERNAME_LEN + 64];
    snprintf(left_msg, sizeof(left_msg), "%s left the chat", uname);
    build_system_packet(&sys_pkt, MSG_SYSTEM, left_msg);
    broadcast(&sys_pkt, -1);

    return NULL;
}

/*
* Purpose: handle SIGINT/SIGTERM by unblocking accept() so the server can exit cleanly
* Parameters: sig
* Returns: void
*/
static void handle_signal(int sig) {
    (void)sig;
    server_running = 0;
    if (listen_fd >= 0) {
        shutdown(listen_fd, SHUT_RDWR);
        close(listen_fd);
    }
}

/*
* Purpose: main entry point for the chat server; binds, listens, and spawns per-client threads
* Parameters: argc, argv
* Returns: 0 on success, 1 on failure
*/
int main(int argc, char *argv[]) {
    int port = 8080;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_help(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--port") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: --port requires a value\n");
                return 1;
            }
            port = atoi(argv[++i]);
        }
    }

    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].in_use = false;
        clients[i].fd = -1;
    }

    /* Line-buffer stdout so logs show up immediately when redirected to a
       file or pipe (e.g. `docker logs`), not just when attached to a tty. */
    setvbuf(stdout, NULL, _IOLBF, 0);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        return 1;
    }

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(port);

    if (bind(listen_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        perror("bind");
        close(listen_fd);
        return 1;
    }

    if (listen(listen_fd, 16) < 0) {
        perror("listen");
        close(listen_fd);
        return 1;
    }

    printf("MyCord server listening on port %d (max %d clients)\n", port, MAX_CLIENTS);

    while (server_running) {
        struct sockaddr_in client_addr;
        socklen_t addr_len = sizeof(client_addr);
        int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &addr_len);
        if (client_fd < 0) {
            if (!server_running) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            perror("accept");
            continue;
        }

        if (count_clients() >= MAX_CLIENTS) {
            message_t full_pkt;
            build_system_packet(&full_pkt, MSG_DISCONNECT, "Server is full, try again later.");
            send_full(client_fd, &full_pkt);
            close(client_fd);
            continue;
        }

        int idx = reserve_slot(client_fd, client_addr);
        if (idx < 0) {
            close(client_fd);
            continue;
        }

        int *arg = malloc(sizeof(int));
        *arg = idx;
        if (pthread_create(&clients[idx].tid, NULL, client_thread, arg) != 0) {
            perror("pthread_create");
            free(arg);
            close(client_fd);
            release_slot(idx);
            continue;
        }
        pthread_detach(clients[idx].tid);
    }

    printf("\nShutting down MyCord server...\n");

    pthread_mutex_lock(&clients_lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].in_use) {
            message_t bye;
            build_system_packet(&bye, MSG_DISCONNECT, "Server is shutting down.");
            send_full(clients[i].fd, &bye);
            close(clients[i].fd);
        }
    }
    pthread_mutex_unlock(&clients_lock);

    return 0;
}
