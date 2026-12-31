#include "xp_wire.h"

#include <string.h>

static uint32_t crc32_iso(const uint8_t* bytes, size_t size) {
    uint32_t crc = UINT32_MAX;
    while (size--) {
        crc ^= *bytes++;
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return ~crc;
}

static uint64_t read_le(const uint8_t* p, unsigned n) {
    uint64_t value = 0;
    while (n)
        value = (value << 8) | p[--n];
    return value;
}

static void put_le(uint8_t* p, unsigned n, uint64_t value) {
    while (n--) {
        *p++ = (uint8_t)value;
        value >>= 8;
    }
}

static bool valid(xp_key key) {
    return key.connection && key.id && key.type >= XP_REQUEST && key.type <= XP_BLOCK;
}

bool xp_send(xp_key key, const void* data, size_t size, xp_write write, void* ctx) {
    if (!valid(key) || !data || !write || !size || size > XP_MAX ||
        (key.type == XP_BLOCK && size > XP_FRAGMENT))
        return false;
    uint8_t body[XP_BODY] = {1, key.type}, frame[XP_FRAME];
    put_le(body + 2, 8, key.connection);
    put_le(body + 10, 4, key.id);
    body[15] = (uint8_t)((size + XP_FRAGMENT - 1) / XP_FRAGMENT);
    const uint8_t* cursor = data;
    for (body[14] = 0; size; ++body[14]) {
        size_t len = size < XP_FRAGMENT ? size : XP_FRAGMENT;
        put_le(body + 16, 2, len);
        memcpy(body + XP_HEADER, cursor, len);
        put_le(body + XP_HEADER + len, 4, crc32_iso(body, XP_HEADER + len));
        frame[0] = 0x7e;
        size_t used = 1;
        for (size_t i = 0; i < XP_HEADER + len + 4; ++i) {
            uint8_t byte = body[i];
            if (byte == 0x7e || byte == 0x7d) {
                frame[used++] = 0x7d;
                byte ^= 0x20;
            }
            frame[used++] = byte;
        }
        frame[used++] = 0x7e;
        if (!write(ctx, frame, used))
            return false;
        size -= len;
        cursor += len;
    }
    return true;
}

static void consume(xp_decoder* rx, uint64_t now, xp_receive receive, void* ctx) {
    uint8_t* b = rx->body;
    if (rx->used < XP_HEADER + 4 || b[0] != 1 ||
        read_le(b + rx->used - 4, 4) != crc32_iso(b, rx->used - 4))
        return;
    xp_key key = {read_le(b + 2, 8), (uint32_t)read_le(b + 10, 4), b[1]};
    if (!valid(key))
        return;
    unsigned index = b[14], count = b[15];
    size_t len = read_le(b + 16, 2);
    xp_partial *slot = NULL, *free_slot = NULL;
    for (size_t i = 0; i < 2; ++i) {
        xp_partial* s = &rx->pending[i];
        if (!s->count)
            free_slot = s;
        else if (s->key.connection == key.connection && s->key.id == key.id &&
                 s->key.type == key.type)
            slot = s;
    }
    if (!len || rx->used != XP_HEADER + len + 4 || count > XP_PARTS || index >= count ||
        (slot && slot->count != count) || (key.type == XP_BLOCK && count != 1)) {
        if (slot)
            slot->count = 0;
        return;
    }
    uint8_t* payload = b + XP_HEADER;
    if (count == 1) {
        payload[len] = 0;
        receive(ctx, key, payload, len);
        return;
    }
    if (!slot) {
        if (index || !free_slot)
            return;
        slot = free_slot;
        slot->key = key;
        slot->started = now;
        slot->count = count;
        slot->next = 0;
        slot->offsets[0] = 0;
    }
    if (index < slot->next) {
        size_t start = slot->offsets[index];
        if (slot->offsets[index + 1] != start + len || memcmp(slot->data + start, payload, len))
            slot->count = 0;
        return;
    }
    if (index != slot->next) {
        slot->count = 0;
        return;
    }
    size_t offset = slot->offsets[index];
    memcpy(slot->data + offset, payload, len);
    slot->offsets[++slot->next] = offset + len;
    if (slot->next == count) {
        slot->count = 0;
        slot->data[offset + len] = 0;
        receive(ctx, key, slot->data, offset + len);
    }
}

void xp_feed(xp_decoder* rx, const uint8_t* bytes, size_t size, uint64_t now, xp_receive receive,
             void* ctx) {
    for (size_t i = 0; i < 2; ++i) {
        xp_partial* s = &rx->pending[i];
        if (s->count && now - s->started >= 1000)
            s->count = 0;
    }
    while (size--) {
        uint8_t c = *bytes++;
        if (c == 0x7e) {
            if (rx->open && !rx->escaped && rx->used)
                consume(rx, now, receive, ctx);
            rx->open = true;
            rx->escaped = false;
            rx->used = 0;
        } else if (rx->open) {
            if (rx->escaped) {
                if (c != 0x5e && c != 0x5d) {
                    rx->open = false;
                    continue;
                }
                rx->escaped = false;
                c ^= 0x20;
            } else if (c == 0x7d) {
                rx->escaped = true;
                continue;
            }
            if (rx->used == XP_BODY)
                rx->open = false;
            else
                rx->body[rx->used++] = c;
        }
    }
}
