#ifndef MYCORD_COMMON_H
#define MYCORD_COMMON_H

#include <stdint.h>

#define USERNAME_LEN 32
#define MESSAGE_LEN  1024
#define MAX_CLIENTS  64

/* Message types exchanged between client and server. */
enum message_type {
    MSG_LOGIN         = 0,   /* client -> server: announce a new session         */
    MSG_LOGOUT        = 1,   /* client -> server: graceful disconnect            */
    MSG_MESSAGE_SEND  = 2,   /* client -> server: chat message to broadcast      */
    MSG_MESSAGE_RECV  = 10,  /* server -> client: broadcasted chat message       */
    MSG_DISCONNECT    = 12,  /* server -> client: server is dropping this client */
    MSG_SYSTEM        = 13,  /* server -> client: system / join / leave notice   */
    MSG_USERS_REQUEST = 20,  /* client -> server: request the online user list   */
    MSG_NICK          = 21   /* client -> server: request a username change     */
};

/*
 * Wire format for every packet. Fixed-size and packed so both sides agree on
 * layout regardless of platform (all multi-byte integer fields are sent in
 * network byte order via htonl/ntohl).
 */
typedef struct __attribute__((packed)) Message {
    uint32_t type;
    uint32_t timestamp;
    char username[USERNAME_LEN];
    char message[MESSAGE_LEN];
} message_t;

#endif /* MYCORD_COMMON_H */
