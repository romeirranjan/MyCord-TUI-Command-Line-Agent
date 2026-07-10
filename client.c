#include <stdbool.h>
#include <stdio.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <signal.h>
#include <ctype.h>
#include <stdint.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <pwd.h>

#include "common.h"

#define UI_RESET        "\033[0m"
#define UI_BOLD         "\033[1m"
#define UI_DIM          "\033[2m"
#define UI_NEON_PINK    "\033[38;5;207m"
#define UI_NEON_CYAN    "\033[38;5;51m"
#define UI_NEON_GREEN   "\033[38;5;118m"
#define UI_NEON_YELLOW  "\033[38;5;226m"
#define UI_NEON_PURPLE  "\033[38;5;171m"
#define UI_NEON_ORANGE  "\033[38;5;214m"
#define UI_MUTED        "\033[38;5;240m"
#define UI_WHITE        "\033[97m"

typedef struct Settings {
    struct sockaddr_in server;
    bool quiet;
    int socket_fd;
    bool running;
    char username[USERNAME_LEN];
} settings_t;

static settings_t settings = {0};

#define MAX_MESSAGES 1000

typedef enum {
    KEY_UNKNOWN = -1,
    KEY_ARROW_UP = 1000,
    KEY_ARROW_DOWN,
    KEY_ENTER,
    KEY_BACKSPACE,
    KEY_CTRL_C
} tui_key_t;

typedef struct {
    char messages[MAX_MESSAGES][1200];
    int count;
    int scroll_offset;
    char input[MESSAGE_LEN];
    int input_len;
    struct termios orig_termios;
    pthread_mutex_t lock;
} tui_state_t;

static tui_state_t tui = {
    .lock = PTHREAD_MUTEX_INITIALIZER
};

static int use_tui = 0;

/* Forward declarations for functions that reference each other out of order. */
void tui_add_message(const char *msg);
void tui_draw_ui(void);
static int send_command(const char *line);

/*
* Purpose: print help usage information for the program
* Parameters: prog
* Returns: void
*/
static void h_print_help(const char *prog) {
    printf(
        "Usage: %s [-h] [--port PORT] [--ip IP] [--quiet] [--tui]\n",
        prog
    );
    printf(
        "\noptions:\n"
    );
    printf(
        "  --port PORT port to connect to (default: 8080)\n"
    );
    printf(
        "  --ip IP IP to connect to (default: \"127.0.0.1\")\n"
    );
    printf(
        "  --quiet reduce normal output\n"
    );
    printf(
        "  --tui enable text user interface\n"
    );
}

/*
* Purpose: print the in-chat slash command help text
* Parameters: none
* Returns: void
*/
static void print_chat_help(void) {
    const char *lines[] = {
        "Available commands:",
        "  /help           Show this help message",
        "  /quit           Leave the chat",
        "  /clear          Clear the local chat window",
        "  /users          List users currently online",
        "  /nick NAME      Change your display name",
        NULL
    };
    if (use_tui) {
        for (int i = 0; lines[i] != NULL; i++) {
            tui_add_message(lines[i]);
        }
    } else {
        for (int i = 0; lines[i] != NULL; i++) {
            printf("%s\n", lines[i]);
        }
        fflush(stdout);
    }
}

/*
* Purpose: parse command line arguments to configure settings
* Parameters: argc, argv
* Returns: 0 on success, 1 on help, -1 on error
*/
int process_args(int argc, char *argv[]) {
    int port = 8080;
    char ip[64];
    strncpy(ip, "127.0.0.1", sizeof(ip) - 1);
    ip[sizeof(ip) - 1] = '\0';
    settings.quiet = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            h_print_help(argv[0]);
            return 1;
        } else if (strcmp(argv[i], "--port") == 0) {
            if (i + 1 >= argc) {
                return -1;
            }
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ip") == 0) {
            if (i + 1 >= argc) {
                return -1;
            }
            strncpy(ip, argv[++i], sizeof(ip) - 1);
        } else if (strcmp(argv[i], "--quiet") == 0) {
            settings.quiet = true;
        } else if (strcmp(argv[i], "--tui") == 0) {
            use_tui = 1;
        }
    }

    memset(&settings.server, 0, sizeof(settings.server));
    settings.server.sin_family = AF_INET;
    settings.server.sin_port = htons(port);
    inet_pton(AF_INET, ip, &settings.server.sin_addr);
    return 0;
}

/*
* Purpose: retrieve the current system username from the environment
* Parameters: none
* Returns: 0 on success, -1 on failure
*/
int get_username() {
    const char *src = getenv("USER");
    if (src == NULL || strlen(src) == 0) {
        src = getenv("LOGNAME");
    }
    if (src == NULL || strlen(src) == 0) {
        src = getlogin();
    }
    if (src == NULL || strlen(src) == 0) {
        /* No env vars and no controlling terminal (common in containers,
           CI, or when stdin is piped) — fall back to the /etc/passwd entry
           for the current uid, then finally a generic placeholder. */
        struct passwd *pw = getpwuid(getuid());
        if (pw != NULL && pw->pw_name != NULL && strlen(pw->pw_name) > 0) {
            src = pw->pw_name;
        }
    }
    if (src == NULL || strlen(src) == 0) {
        src = "guest";
    }

    strncpy(settings.username, src, USERNAME_LEN - 1);
    settings.username[USERNAME_LEN - 1] = '\0';
    return 0;
}

/*
* Purpose: send an entire message packet to the server
* Parameters: pkt
* Returns: 0 on success, -1 on error
*/
static int h_send_full(const message_t *pkt) {
    const char *buf;
    size_t left;
    ssize_t n;
    buf = (const char *)pkt;
    left = sizeof(message_t);
    while (left > 0) {
        n = write(settings.socket_fd, buf, left);
        if (n <= 0) {
            return -1;
        }
        buf = buf + n;
        left = left - n;
    }
    return 0;
}

/*
* Purpose: notify the server of a user logout action
* Parameters: none
* Returns: void
*/
static void h_send_logout(void) {
    message_t pkt;
    if (settings.socket_fd < 0) {
        return;
    }
    memset(&pkt, 0, sizeof(pkt));
    pkt.type = htonl(MSG_LOGOUT);
    h_send_full(&pkt);
}

/*
* Purpose: handles incoming termination signals for clean shutdown
* Parameters: sig
* Returns: void
*/
void handle_signal(int sig) {
    (void)sig;
    if (!settings.running) {
        return;
    }
    settings.running = false;
    h_send_logout();
    if (settings.socket_fd >= 0) {
        shutdown(settings.socket_fd, SHUT_RDWR);
    }
}

/*
* Purpose: read exactly n bytes from the server socket
* Parameters: buf, n
* Returns: number of bytes read or -1 on error
*/
ssize_t perform_full_read(void *buf, size_t n) {
    char *ptr = (char *)buf;
    size_t left = n;
    while (left > 0) {
        ssize_t bytes = read(settings.socket_fd, ptr, left);
        if (bytes == 0) {
            return 0;
        }
        if (bytes < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        ptr += bytes;
        left -= bytes;
    }
    return (ssize_t)n;
}

/*
* Purpose: format a network timestamp into a human readable string
* Parameters: net_ts, buf, buflen
* Returns: void
*/
static void h_format_timestamp(uint32_t net_ts, char *buf, size_t buflen) {
    time_t t = (time_t)ntohl(net_ts);
    struct tm *tm_ptr = localtime(&t);
    if (tm_ptr == NULL) {
        snprintf(buf, buflen, "??:??:??");
        return;
    }
    strftime(buf, buflen, "%H:%M:%S", tm_ptr);
}

/*
* Purpose: background thread to listen for incoming server messages
* Parameters: arg
* Returns: NULL
*/
void* receive_messages_thread(void* arg) {
    message_t pkt;
    char ts[32];
    (void)arg;

    while (settings.running) {
        if (perform_full_read(&pkt, sizeof(pkt)) <= 0) {
            if (settings.running) {
                settings.running = false;
            }
            break;
        }

        uint32_t type = ntohl(pkt.type);
        char buffer[1200];

        if (type == MSG_MESSAGE_RECV) {
            h_format_timestamp(pkt.timestamp, ts, sizeof(ts));
            if (strcmp(pkt.username, settings.username) == 0) {
                snprintf(
                    buffer, sizeof(buffer), "%s%s%s  %s%s%s %s%s%s",
                    UI_MUTED, ts, UI_RESET, UI_NEON_GREEN, UI_BOLD, pkt.username, UI_WHITE, pkt.message, UI_RESET
                );
            } else {
                snprintf(
                    buffer, sizeof(buffer), "%s%s%s  %s%s%s %s%s%s",
                    UI_MUTED, ts, UI_RESET, UI_NEON_PINK, UI_BOLD, pkt.username, UI_WHITE, pkt.message, UI_RESET
                );
            }
        } else if (type == MSG_SYSTEM) {
            snprintf(
                buffer, sizeof(buffer), "%s%s SYS %s %s%s",
                UI_BOLD, UI_NEON_YELLOW, UI_RESET, UI_NEON_YELLOW, pkt.message
            );
        } else if (type == MSG_DISCONNECT) {
            snprintf(
                buffer, sizeof(buffer), "%s%s BYE %s %s%s",
                UI_BOLD, UI_NEON_ORANGE, UI_RESET, UI_NEON_ORANGE, pkt.message
            );
            settings.running = false;
        } else {
            continue;
        }

        if (use_tui) {
            tui_add_message(buffer);
            tui_draw_ui();
        } else {
            printf("%s\n", buffer);
            fflush(stdout);
        }
    }
    return NULL;
}

/*
* Purpose: validate that a message contains only printable characters and is correct length
* Parameters: msg
* Returns: 1 if valid, 0 otherwise
*/
static int h_validate_message(const char *msg) {
    int len = strlen(msg);
    if (len == 0 || len > MESSAGE_LEN - 1) {
        return 0;
    }
    for (int i = 0; i < len; i++) {
        if (!isprint((unsigned char)msg[i])) {
            return 0;
        }
    }
    return 1;
}

/*
* Purpose: intercept local slash commands before a line would otherwise be sent as chat
* Parameters: line - the raw input line (leading/trailing whitespace already stripped by caller)
* Returns: 1 if the line was a recognized command (handled locally, do not send as chat),
*          0 if it was not a command and should be treated as a normal chat message
*/
static int send_command(const char *line) {
    if (line[0] != '/') {
        return 0;
    }

    if (strcmp(line, "/help") == 0) {
        print_chat_help();
        return 1;
    }

    if (strcmp(line, "/quit") == 0) {
        settings.running = false;
        h_send_logout();
        shutdown(settings.socket_fd, SHUT_RDWR);
        return 1;
    }

    if (strcmp(line, "/clear") == 0) {
        if (use_tui) {
            pthread_mutex_lock(&tui.lock);
            tui.count = 0;
            tui.scroll_offset = 0;
            pthread_mutex_unlock(&tui.lock);
            tui_draw_ui();
        } else {
            printf("\033[H\033[2J");
            fflush(stdout);
        }
        return 1;
    }

    if (strcmp(line, "/users") == 0) {
        message_t pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.type = htonl(MSG_USERS_REQUEST);
        h_send_full(&pkt);
        return 1;
    }

    if (strncmp(line, "/nick ", 6) == 0) {
        const char *new_name = line + 6;
        if (strlen(new_name) == 0) {
            return 1;
        }
        message_t pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.type = htonl(MSG_NICK);
        strncpy(pkt.message, new_name, MESSAGE_LEN - 1);
        h_send_full(&pkt);
        strncpy(settings.username, new_name, USERNAME_LEN - 1);
        settings.username[USERNAME_LEN - 1] = '\0';
        return 1;
    }

    /* Unrecognized slash command: don't send it as chat, just say so. */
    char note[128];
    snprintf(note, sizeof(note), "Unknown command: %s (try /help)", line);
    if (use_tui) {
        tui_add_message(note);
    } else {
        printf("%s\n", note);
        fflush(stdout);
    }
    return 1;
}

/*
* Purpose: enable terminal raw mode for TUI interaction
* Parameters: none
* Returns: void
*/
void tui_enable_raw_mode() {
    struct termios raw;
    tcgetattr(STDIN_FILENO, &tui.orig_termios);
    raw = tui.orig_termios;
    raw.c_lflag &= ~(ECHO | ICANON);
    raw.c_iflag &= ~(IXON);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
    printf("\033[?25h");
}

/*
* Purpose: disable terminal raw mode and restore original settings
* Parameters: none
* Returns: void
*/
void tui_disable_raw_mode() {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &tui.orig_termios);
}

/*
* Purpose: determine the current dimensions of the terminal window
* Parameters: rows, cols
* Returns: void
*/
void tui_get_size(int *rows, int *cols) {
    struct winsize w;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0) {
        *rows = w.ws_row;
        *cols = w.ws_col;
    } else {
        *rows = 24;
        *cols = 80;
    }
}

/*
* Purpose: clear the terminal screen and reset cursor position
* Parameters: none
* Returns: void
*/
void tui_clear_screen() {
    printf("\033[H\033[2J");
}

/*
* Purpose: add a formatted message string to the local TUI message buffer
* Parameters: msg
* Returns: void
*/
void tui_add_message(const char *msg) {
    pthread_mutex_lock(&tui.lock);
    if (tui.count < MAX_MESSAGES) {
        strncpy(tui.messages[tui.count++], msg, 1199);
    } else {
        memmove(&tui.messages[0], &tui.messages[1], sizeof(tui.messages[0]) * (MAX_MESSAGES - 1));
        strncpy(tui.messages[MAX_MESSAGES - 1], msg, 1199);
    }
    pthread_mutex_unlock(&tui.lock);
}

/*
* Purpose: render the complete TUI interface including header, messages, and input bar
* Parameters: none
* Returns: void
*/
void tui_draw_ui() {
    int rows, cols;
    char upper_username[USERNAME_LEN];
    tui_get_size(&rows, &cols);
    (void)cols;
    tui_clear_screen();

    strncpy(upper_username, settings.username, USERNAME_LEN - 1);
    upper_username[USERNAME_LEN - 1] = '\0';
    for (int i = 0; upper_username[i]; i++) {
        upper_username[i] = toupper((unsigned char)upper_username[i]);
    }

    printf(
        "%s%sMYCORD CHAT%s\n",
        UI_BOLD, UI_NEON_PINK, UI_RESET
    );
    printf(
        "%sUSER: %s%s\n",
        UI_NEON_PURPLE, upper_username, UI_RESET
    );
    printf(
        "%sMESSAGES: %d%s\n",
        UI_NEON_CYAN, tui.count, UI_RESET
    );
    printf(
        "%sSCROLL: %d%s  %s(/help for commands)%s\n\n",
        UI_NEON_ORANGE, tui.scroll_offset, UI_RESET, UI_MUTED, UI_RESET
    );

    int visible = rows - 9;
    if (visible < 1) {
        visible = 1;
    }

    pthread_mutex_lock(&tui.lock);
    int start = tui.count - visible - tui.scroll_offset;
    if (start < 0) {
        start = 0;
    }

    for (int i = 0; i < visible; i++) {
        int idx = start + i;
        if (idx < tui.count) {
            printf("  %s\n", tui.messages[idx]);
        } else {
            printf("\n");
        }
    }
    pthread_mutex_unlock(&tui.lock);

    printf(
        "\n%s%s  CHAT%s\n",
        UI_BOLD, UI_NEON_PINK, UI_RESET
    );
    printf(
        "%s >%s %s",
        UI_NEON_GREEN, UI_RESET, tui.input
    );
    fflush(stdout);
}

/*
* Purpose: read a single key or escape sequence from the terminal
* Parameters: none
* Returns: the key pressed as an integer
*/
int tui_read_key() {
    char c;
    if (read(STDIN_FILENO, &c, 1) != 1) {
        return KEY_UNKNOWN;
    }
    if (c == 3) {
        return KEY_CTRL_C;
    }
    if (c == '\033') {
        char seq[2];
        if (read(STDIN_FILENO, &seq[0], 1) != 1) {
            return KEY_UNKNOWN;
        }
        if (read(STDIN_FILENO, &seq[1], 1) != 1) {
            return KEY_UNKNOWN;
        }
        if (seq[1] == 'A') {
            return KEY_ARROW_UP;
        }
        if (seq[1] == 'B') {
            return KEY_ARROW_DOWN;
        }
        return KEY_UNKNOWN;
    }
    if (c == '\n' || c == '\r') {
        return KEY_ENTER;
    }
    if (c == 127 || c == 8) {
        return KEY_BACKSPACE;
    }
    return c;
}

/*
* Purpose: process keyboard input and update TUI state or send messages
* Parameters: key
* Returns: void
*/
void tui_handle_key(int key) {
    if (key == KEY_CTRL_C) {
        settings.running = false;
        h_send_logout();
        return;
    }
    if (key == KEY_BACKSPACE && tui.input_len > 0) {
        tui.input[--tui.input_len] = '\0';
    } else if (key == KEY_ENTER && tui.input_len > 0) {
        if (!h_validate_message(tui.input)) {
            tui.input_len = 0;
            tui.input[0] = '\0';
            return;
        }

        if (send_command(tui.input)) {
            tui.input_len = 0;
            tui.input[0] = '\0';
            tui.scroll_offset = 0;
            return;
        }

        message_t pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.type = htonl(MSG_MESSAGE_SEND);
        strncpy(pkt.message, tui.input, MESSAGE_LEN - 1);
        h_send_full(&pkt);
        tui.input_len = 0;
        tui.input[0] = '\0';
        tui.scroll_offset = 0;
    } else if (key == KEY_ARROW_UP) {
        if (tui.scroll_offset < tui.count) {
            tui.scroll_offset++;
        }
    } else if (key == KEY_ARROW_DOWN) {
        if (tui.scroll_offset > 0) {
            tui.scroll_offset--;
        }
    } else if (isprint(key) && tui.input_len < MESSAGE_LEN - 1) {
        tui.input[tui.input_len++] = (char)key;
        tui.input[tui.input_len] = '\0';
    }
}

/*
* Purpose: main execution loop for the TUI mode
* Parameters: none
* Returns: void
*/
void tui_loop() {
    tui_enable_raw_mode();
    tui_add_message("\033[38;5;118m[SYSTEM] MYCORD SECURE CHANNEL ESTABLISHED. Type /help for commands.\033[0m");
    while (settings.running) {
        tui_draw_ui();
        tui_handle_key(tui_read_key());
    }
    tui_disable_raw_mode();
    printf(UI_RESET "\n");
}

/*
* Purpose: main entry point for the chat client application
* Parameters: argc, argv
* Returns: 0 on success, 1 on failure
*/
int main(int argc, char *argv[]) {
    struct sigaction sa;
    pthread_t recv_tid;

    settings.running = true;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    int arg_status = process_args(argc, argv);
    if (arg_status != 0) {
        return arg_status < 0 ? 1 : 0;
    }
    if (get_username() != 0) {
        fprintf(stderr, "Error: could not determine username\n");
        return 1;
    }

    settings.socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (settings.socket_fd < 0) {
        perror("socket");
        return 1;
    }
    if (connect(settings.socket_fd, (struct sockaddr *)&settings.server, sizeof(settings.server)) < 0) {
        perror("Connect failed");
        return 1;
    }

    message_t login_pkt;
    memset(&login_pkt, 0, sizeof(login_pkt));
    login_pkt.type = htonl(MSG_LOGIN);
    strncpy(login_pkt.username, settings.username, USERNAME_LEN - 1);
    h_send_full(&login_pkt);

    pthread_create(&recv_tid, NULL, receive_messages_thread, NULL);

    if (use_tui) {
        tui_loop();
    } else {
        if (!settings.quiet) {
            printf("Connected as %s. Type /help for commands.\n", settings.username);
        }
        char *line = NULL;
        size_t cap = 0;
        while (settings.running && getline(&line, &cap, stdin) > 0) {
            line[strcspn(line, "\n")] = 0;
            if (!h_validate_message(line)) {
                continue;
            }
            if (send_command(line)) {
                continue;
            }
            message_t p;
            memset(&p, 0, sizeof(p));
            p.type = htonl(MSG_MESSAGE_SEND);
            strncpy(p.message, line, MESSAGE_LEN - 1);
            h_send_full(&p);
        }
        free(line);
    }

    settings.running = false;
    shutdown(settings.socket_fd, SHUT_RDWR);
    pthread_join(recv_tid, NULL);
    close(settings.socket_fd);
    return 0;
}
