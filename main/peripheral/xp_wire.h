#ifndef XATOM_XP_WIRE_H
#define XATOM_XP_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { XP_REQUEST = 1, XP_REPLY, XP_EVENT, XP_BLOCK };
enum {
    XP_HEADER = 18,
    XP_FRAGMENT = 256,
    XP_PARTS = 16,
    XP_MAX = XP_FRAGMENT * XP_PARTS,
    XP_BODY = XP_HEADER + XP_FRAGMENT + 4,
    XP_FRAME = 2 * XP_BODY + 2
};

typedef struct {
    uint64_t connection;
    uint32_t id;
    uint8_t type;
} xp_key;

typedef struct {
    xp_key key;
    uint64_t started;
    uint8_t count, next;
    uint16_t offsets[XP_PARTS + 1];
    uint8_t data[XP_MAX + 1];
} xp_partial;

// One decoder per direction, allocated outside the task stack. Zero to reset.
typedef struct {
    xp_partial pending[2];
    uint8_t body[XP_BODY];
    size_t used;
    bool open, escaped;
} xp_decoder;

// Callbacks consume borrowed bytes synchronously. Never re-enter the same
// decoder.
typedef bool (*xp_write)(void* ctx, const uint8_t* frame, size_t size);
typedef void (*xp_receive)(void* ctx, xp_key key, const uint8_t* data, size_t size);
bool xp_send(xp_key key, const void* data, size_t size, xp_write write, void* ctx);
void xp_feed(xp_decoder* rx, const uint8_t* bytes, size_t size, uint64_t now_ms, xp_receive receive,
             void* ctx);

#ifdef __cplusplus
}
#endif
#endif
