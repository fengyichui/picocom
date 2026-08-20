#ifndef HEXDUMP_H
#define HEXDUMP_H

#include <stddef.h>

int hexdump_format_line(char *out, size_t outlen, size_t offset,
                        const unsigned char *data, size_t len);

#endif
