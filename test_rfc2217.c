#include "rfc2217.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>

static int test_live(const char *url)
{
    unsigned char reset[] = {0x01, 0x03, 0x0c, 0x00};
    unsigned char response[16];
    fd_set rdset;
    struct timeval timeout = {3, 0};
    int fd, n, total = 0;

    fd = rfc2217_open(url, 460800, 0, 8, 1, 0, 1, 1);
    if (fd < 0) return 1;
    if (rfc2217_get_mctl(fd) != 1) return 1;
    for (int attempt = 0; attempt < 4; attempt++) {
        total = 0;
        if (rfc2217_write(fd, reset, sizeof(reset)) != (ssize_t)sizeof(reset)) return 1;
        while (total < 7) {
            timeout.tv_sec = 3;
            timeout.tv_usec = 0;
            FD_ZERO(&rdset); FD_SET(fd, &rdset);
            if (select(fd + 1, &rdset, NULL, NULL, &timeout) != 1) return 1;
            n = rfc2217_read(fd, response + total, sizeof(response) - total);
            if (n > 0) total += n;
            else if (n == 0 || errno != EAGAIN) return 1;
        }
        if (memcmp(response, "\x04\x0e\x04\x01\x03\x0c\x00", 7) != 0) return 1;
    }
    rfc2217_close(fd);
    return 0;
}

int main(int argc, char **argv)
{
    unsigned char in[] = {0x01, 0xff, 0x03};
    unsigned char out[8];
    size_t n;

    n = rfc2217_encode_data(in, sizeof(in), out, sizeof(out));
    assert(n == 4);
    assert(out[0] == 0x01 && out[1] == 0xff && out[2] == 0xff && out[3] == 0x03);

    {
        unsigned char frame[] = {0xff, 0xfb, 0x00, 0x5a, 0xff, 0xfa, 0x2c, 0x01, 0, 0, 0, 0, 0xff, 0xf0, 0x03};
        n = rfc2217_decode_data(frame, sizeof(frame), out, sizeof(out));
        assert(n == 2);
        assert(out[0] == 0x5a && out[1] == 0x03);
    }

    puts("rfc2217 protocol tests passed");
    if (argc == 2) {
        assert(test_live(argv[1]) == 0);
        puts("rfc2217 HCI Reset test passed");
    }
    return 0;
}
