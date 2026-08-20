#include "hexdump.h"
#include <ctype.h>
#include <stdio.h>

int
hexdump_format_line(char *out, size_t outlen, size_t offset,
                    const unsigned char *data, size_t len)
{
    size_t i;
    int n = snprintf(out, outlen, "%08zx  ", offset);

    if (n < 0 || (size_t)n >= outlen) return -1;
    for (i = 0; i < 16; i++) {
        int r;
        if (i < len)
            r = snprintf(out + n, outlen - (size_t)n, "%02x ", data[i]);
        else
            r = snprintf(out + n, outlen - (size_t)n, "   ");
        if (r < 0 || (size_t)r >= outlen - (size_t)n) return -1;
        n += r;
    }
    if ((size_t)n + 4 + len >= outlen) return -1;
    out[n++] = '|';
    for (i = 0; i < len; i++) out[n++] = isprint(data[i]) ? data[i] : '.';
    out[n++] = '|';
    out[n++] = '\r';
    out[n++] = '\n';
    out[n] = '\0';
    return n;
}
