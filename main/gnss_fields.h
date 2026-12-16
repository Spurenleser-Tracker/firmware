#pragma once
#include <stddef.h>
#include <string.h>

static inline size_t gnss_split_fields(char *text, char **fields, size_t capacity)
{
#ifdef TRACKER_TCALL
    const char prefix[] = "+CGNSSINFO:";
#else
    const char prefix[] = "+CGNSINF:";
#endif
    if (strncmp(text, prefix, sizeof(prefix) - 1) != 0 || !capacity) return 0;
    char *cursor = text + sizeof(prefix) - 1;
    while (*cursor == ' ') ++cursor;
    cursor[strcspn(cursor, "\r\n")] = '\0';
    size_t count = 0;
    for (;;) {
        fields[count++] = cursor;
        char *comma = strchr(cursor, ',');
        if (!comma || count == capacity) break;
        *comma = '\0';
        cursor = comma + 1;
    }
    return count;
}
