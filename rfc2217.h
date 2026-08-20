#ifndef RFC2217_H
#define RFC2217_H

#include <stddef.h>
#include <sys/types.h>

int rfc2217_is_url(const char *url);
int rfc2217_open(const char *url, int baud, int parity, int databits,
                int stopbits, int flow, int dtr, int rts);
int rfc2217_close(int fd);
ssize_t rfc2217_read(int fd, void *buf, size_t len);
ssize_t rfc2217_write(int fd, const void *buf, size_t len);
int rfc2217_set_baudrate(int fd, int baud);
int rfc2217_set_parity(int fd, int parity);
int rfc2217_set_databits(int fd, int bits);
int rfc2217_set_stopbits(int fd, int stopbits);
int rfc2217_set_flow(int fd, int flow);
int rfc2217_set_dtr(int fd, int on);
int rfc2217_set_rts(int fd, int on);
int rfc2217_break(int fd);
int rfc2217_flush(int fd, int both);
int rfc2217_get_baudrate(int fd);
int rfc2217_get_parity(int fd);
int rfc2217_get_databits(int fd);
int rfc2217_get_stopbits(int fd);
int rfc2217_get_flow(int fd);
int rfc2217_get_mctl(int fd);
size_t rfc2217_encode_data(const unsigned char *in, size_t len,
                           unsigned char *out, size_t outlen);
size_t rfc2217_decode_data(const unsigned char *in, size_t len,
                           unsigned char *out, size_t outlen);

#endif
