#include "hexdump.h"
#include <assert.h>
#include <string.h>

int main(void)
{
    unsigned char data[] = {0x01, 0x41, 0x7e, 0x00};
    char output[128];
    int n;

    n = hexdump_format_line(output, sizeof(output), 0x10, data, sizeof(data));
    assert(n > 0);
    assert(strcmp(output,
                  "00000010  01 41 7e 00                                     |.A~.|\r\n") == 0);
    return 0;
}
