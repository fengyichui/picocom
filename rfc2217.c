#include "rfc2217.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <unistd.h>

#define IAC 255
#define SB 250
#define SE 240
#define WILL 251
#define WONT 252
#define DO 253
#define DONT 254
#define BINARY 0
#define SGA 3
#define COM_PORT 44
#define SET_BAUD 1
#define SET_DATA 2
#define SET_PARITY 3
#define SET_STOP 4
#define SET_CONTROL 5
#define PURGE 12

struct rfc_state {
    int fd, baud, parity, bits, stop, flow, dtr, rts, mctl;
    int state;
    unsigned char sb[256];
    size_t sb_len;
    struct rfc_state *next;
};
static struct rfc_state *states;

ssize_t rfc2217_read(int fd, void *buf, size_t len);

static void wait_for_negotiation(int fd, int timeout_ms)
{
    unsigned char discard[256];
    struct timeval tv;
    fd_set rdset;
    int loops = timeout_ms / 20;

    while (loops-- > 0) {
        FD_ZERO(&rdset);
        FD_SET(fd, &rdset);
        tv.tv_sec = 0;
        tv.tv_usec = 20000;
        if (select(fd + 1, &rdset, NULL, NULL, &tv) > 0)
            (void)rfc2217_read(fd, discard, sizeof(discard));
    }
}

static struct rfc_state *find_state(int fd)
{
    struct rfc_state *s;
    for (s = states; s; s = s->next) if (s->fd == fd) return s;
    return NULL;
}

int rfc2217_is_url(const char *url)
{
    return url && strncasecmp(url, "rfc2217://", 10) == 0;
}

static int send_all(int fd, const unsigned char *p, size_t n)
{
    while (n) {
        ssize_t r = send(fd, p, n, MSG_NOSIGNAL);
        if (r > 0) { p += r; n -= (size_t)r; continue; }
        if (r < 0 && errno == EINTR) continue;
        return -1;
    }
    return 0;
}

static int telnet_option_supported(unsigned char option)
{
    return option == BINARY || option == SGA || option == COM_PORT;
}

static int subneg(int fd, unsigned char cmd, const void *data, size_t len)
{
    unsigned char frame[300];
    size_t i = 0, j;
    frame[i++] = IAC; frame[i++] = SB; frame[i++] = COM_PORT; frame[i++] = cmd;
    for (j = 0; j < len && i + 2 < sizeof(frame); j++) {
        frame[i++] = ((const unsigned char *)data)[j];
        if (frame[i - 1] == IAC) frame[i++] = IAC;
    }
    frame[i++] = IAC; frame[i++] = SE;
    return send_all(fd, frame, i);
}

int rfc2217_open(const char *url, int baud, int parity, int databits,
                 int stopbits, int flow, int dtr, int rts)
{
    const char *p;
    char host[256], *end;
    long port;
    struct addrinfo hints, *ai, *it;
    int fd = -1, fl, one = 1;
    struct rfc_state *s;
    if (!rfc2217_is_url(url)) { errno = EINVAL; return -1; }
    p = url + 10; end = strchr(p, ':');
    if (!end || end == p || (size_t)(end - p) >= sizeof(host)) { errno = EINVAL; return -1; }
    memcpy(host, p, (size_t)(end - p)); host[end - p] = '\0';
    port = strtol(end + 1, &end, 10);
    if (*end || port < 1 || port > 65535) { errno = EINVAL; return -1; }
    memset(&hints, 0, sizeof(hints)); hints.ai_socktype = SOCK_STREAM; hints.ai_family = AF_UNSPEC;
    { char ps[16]; snprintf(ps, sizeof(ps), "%ld", port); if (getaddrinfo(host, ps, &hints, &ai) != 0) { errno = EHOSTUNREACH; return -1; } }
    for (it = ai; it; it = it->ai_next) {
        fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol); if (fd < 0) continue;
        if (connect(fd, it->ai_addr, it->ai_addrlen) == 0) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(ai); if (fd < 0) return -1;
    fl = fcntl(fd, F_GETFL, 0); fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    { unsigned char n[] = {IAC,WILL,BINARY,IAC,WILL,COM_PORT,IAC,DO,BINARY,IAC,DO,SGA,IAC,WILL,SGA,IAC,DO,COM_PORT}; send_all(fd, n, sizeof(n)); }
    s = calloc(1, sizeof(*s)); if (!s) { close(fd); errno = ENOMEM; return -1; }
    s->fd=fd; s->baud=baud; s->parity=parity; s->bits=databits; s->stop=stopbits; s->flow=flow; s->dtr=dtr; s->rts=rts; s->mctl=0;
    s->next=states; states=s;
    wait_for_negotiation(fd, 100);
    rfc2217_set_baudrate(fd, baud); rfc2217_set_databits(fd, databits); rfc2217_set_parity(fd, parity); rfc2217_set_stopbits(fd, stopbits); rfc2217_set_flow(fd, flow); rfc2217_set_dtr(fd, dtr); rfc2217_set_rts(fd, rts);
    wait_for_negotiation(fd, 100);
    return fd;
}

int rfc2217_close(int fd)
{
    struct rfc_state **pp = &states;
    int result;
    while (*pp && (*pp)->fd != fd) pp = &(*pp)->next;
    if (!*pp) {
        shutdown(fd, SHUT_RDWR);
        return close(fd);
    }
    { struct rfc_state *s = *pp; *pp = s->next; free(s); }
    shutdown(fd, SHUT_RDWR);
    result = close(fd);
    return result;
}

size_t rfc2217_encode_data(const unsigned char *in, size_t len, unsigned char *out, size_t outlen)
{ size_t i, n=0; for(i=0;i<len;i++){ if(n>=outlen) break; out[n++]=in[i]; if(in[i]==IAC){if(n>=outlen) break;out[n++]=IAC;} } return n; }

size_t rfc2217_decode_data(const unsigned char *in, size_t len, unsigned char *out, size_t outlen)
{ size_t i,n=0; int st=0; for(i=0;i<len;i++){ unsigned char c=in[i]; if(st==0){if(c==IAC)st=1;else if(n<outlen)out[n++]=c;}else if(st==1){if(c==IAC){if(n<outlen)out[n++]=c;st=0;}else if(c==SB)st=2;else if(c==DO||c==DONT||c==WILL||c==WONT)st=c;else st=0;}else if(st==DO||st==DONT||st==WILL||st==WONT)st=0;else if(st==2){if(c==IAC)st=3;}else if(st==3){st=(c==SE)?0:2;} } return n; }

ssize_t rfc2217_read(int fd, void *buf, size_t len)
{
    struct rfc_state *s = find_state(fd); unsigned char in[1024]; ssize_t r; size_t n=0,i;
    if (!s) return read(fd, buf, len);
    do {
        r = recv(fd, in, sizeof(in), 0);
        if (r <= 0) return n ? (ssize_t)n : r;
        for(i=0;i<(size_t)r && n<len;i++){ unsigned char c=in[i]; if(s->state==0){if(c==IAC)s->state=1;else ((unsigned char*)buf)[n++]=c;} else if(s->state==1){if(c==IAC){if(n<len)((unsigned char*)buf)[n++]=c;s->state=0;} else if(c==SB){s->state=2;s->sb_len=0;} else if(c==DO||c==DONT||c==WILL||c==WONT){s->state=c;} else s->state=0;} else if(s->state==DO||s->state==DONT||s->state==WILL||s->state==WONT){ unsigned char reply; if(s->state==DO) reply=telnet_option_supported(c)?WILL:WONT; else if(s->state==WILL) reply=telnet_option_supported(c)?DO:DONT; else reply=(s->state==DONT)?WONT:DONT; { unsigned char a[3]={IAC,reply,c}; send_all(fd,a,3); } s->state=0; } else if(s->state==2){ if(c==IAC)s->state=3; else if(s->sb_len<sizeof(s->sb))s->sb[s->sb_len++]=c; } else { if(c==SE){s->state=0;s->sb_len=0;} else {s->state=2;} } }
    } while (n == 0);
    return (ssize_t)n;
}

ssize_t rfc2217_write(int fd, const void *buf, size_t len)
{ const unsigned char *p=buf; size_t off=0; unsigned char tmp[2048]; while(off<len){size_t chunk=len-off; if(chunk>sizeof(tmp)/2)chunk=sizeof(tmp)/2; size_t n=rfc2217_encode_data(p+off,chunk,tmp,sizeof(tmp)); if(send_all(fd,tmp,n)<0)return -1; off+=chunk;} return (ssize_t)len; }

static int set1(int fd, unsigned char cmd, unsigned char v){ struct rfc_state*s=find_state(fd); if(!s)return -1; if(subneg(fd,cmd,&v,1)<0)return -1; return 0; }
int rfc2217_set_baudrate(int fd,int v){struct rfc_state*s=find_state(fd);uint32_t x=htonl((uint32_t)v);if(!s||subneg(fd,SET_BAUD,&x,4)<0)return -1;s->baud=v;return 0;}
int rfc2217_set_databits(int fd,int v){struct rfc_state*s=find_state(fd);if(!s||set1(fd,SET_DATA,(unsigned char)v)<0)return -1;s->bits=v;return 0;}
int rfc2217_set_parity(int fd,int v){struct rfc_state*s=find_state(fd);unsigned char p=(v==1)?3:(v==2)?2:(v==3)?4:(v==4)?5:1;if(!s||set1(fd,SET_PARITY,p)<0)return -1;s->parity=v;return 0;}
int rfc2217_set_stopbits(int fd,int v){struct rfc_state*s=find_state(fd);unsigned char p=(v==2)?2:1;if(!s||set1(fd,SET_STOP,p)<0)return -1;s->stop=v;return 0;}
int rfc2217_set_flow(int fd,int v){struct rfc_state*s=find_state(fd);unsigned char p=(v==1)?3:(v==2)?2:1;if(!s||set1(fd,SET_CONTROL,p)<0)return -1;s->flow=v;return 0;}
int rfc2217_set_dtr(int fd,int on){struct rfc_state*s=find_state(fd);if(!s||set1(fd,SET_CONTROL,on?8:9)<0)return -1;s->dtr=on;return 0;}
int rfc2217_set_rts(int fd,int on){struct rfc_state*s=find_state(fd);if(!s||set1(fd,SET_CONTROL,on?11:12)<0)return -1;s->rts=on;return 0;}
int rfc2217_break(int fd){return set1(fd,SET_CONTROL,5);}
int rfc2217_flush(int fd,int both){unsigned char p=both?3:1;return set1(fd,PURGE,p);}
int rfc2217_get_baudrate(int fd){struct rfc_state*s=find_state(fd);return s?s->baud:-1;} int rfc2217_get_parity(int fd){struct rfc_state*s=find_state(fd);return s?s->parity:-1;} int rfc2217_get_databits(int fd){struct rfc_state*s=find_state(fd);return s?s->bits:-1;} int rfc2217_get_stopbits(int fd){struct rfc_state*s=find_state(fd);return s?s->stop:-1;} int rfc2217_get_flow(int fd){struct rfc_state*s=find_state(fd);return s?s->flow:-1;} int rfc2217_get_mctl(int fd){struct rfc_state*s=find_state(fd);return s?1:-1;}
