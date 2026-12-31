#include "xp_json.h"
#include <math.h>
#include <string.h>

bool xp_uint(const cJSON* v, uint64_t max) {
    return cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble <= (double)max &&
           floor(v->valuedouble) == v->valuedouble;
}
bool xp_string(const cJSON* v) {
    return cJSON_IsString(v) && v->valuestring[0] && strlen(v->valuestring) <= 64;
}

// Bound recursion before invoking cJSON. Reject embedded NULs (including
// escaped ones), malformed UTF-8, and unescaped control characters in strings.
static bool bounded(const uint8_t* s, size_t n) {
    unsigned depth = 0;
    bool quoted = false;
    for (size_t i = 0; i < n; ++i) {
        uint8_t c = s[i];
        if (c >= 0x80) {
            if (c < 0xc2 || c > 0xf4)
                return false;
            unsigned tail = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
            if (i + tail >= n)
                return false;
            uint8_t next = s[i + 1];
            if ((c == 0xe0 && next < 0xa0) || (c == 0xed && next >= 0xa0) ||
                (c == 0xf0 && next < 0x90) || (c == 0xf4 && next >= 0x90))
                return false;
            while (tail--)
                if ((s[++i] & 0xc0) != 0x80)
                    return false;
        } else if (c < ' ') {
            if (quoted || (c != '\n' && c != '\r' && c != '\t'))
                return false;
        } else if (quoted && c == '\\') {
            if (++i == n || !s[i] || s[i] >= 0x80 || (i + 5 <= n && !memcmp(s + i, "u0000", 5)))
                return false;
        } else if (c == '"')
            quoted = !quoted;
        else if (!quoted && (c == '[' || c == '{')) {
            if (++depth > 16)
                return false;
        } else if (!quoted && (c == ']' || c == '}')) {
            if (!depth)
                return false;
            --depth;
        }
    }
    return !depth && !quoted;
}

static bool unique(const cJSON* node) {
    if (cJSON_IsNumber(node) && !isfinite(node->valuedouble))
        return false;
    for (const cJSON* item = node->child; item; item = item->next) {
        if (item->string && cJSON_GetObjectItemCaseSensitive(node, item->string) != item)
            return false;
        if (!unique(item))
            return false;
    }
    return true;
}
cJSON* xp_object(const uint8_t* data, size_t size) {
    if (!data || !size || size > XP_MAX || data[size] || !bounded(data, size))
        return NULL;
    cJSON* obj = cJSON_ParseWithLengthOpts((const char*)data, size + 1, NULL, true);
    if (cJSON_IsObject(obj) && unique(obj))
        return obj;
    cJSON_Delete(obj);
    return NULL;
}
