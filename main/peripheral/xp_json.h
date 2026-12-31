#ifndef XATOM_XP_JSON_H
#define XATOM_XP_JSON_H
#include "cJSON.h"
#include "xp_wire.h"
#ifdef __cplusplus
extern "C" {
#endif

// Returns an owned object. Input includes a trailing NUL outside size.
cJSON* xp_object(const uint8_t* data, size_t size);
bool xp_uint(const cJSON* value, uint64_t max);
bool xp_string(const cJSON* value);
#ifdef __cplusplus
}
#endif
#endif
