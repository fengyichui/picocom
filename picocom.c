/* vi: set sw=4 ts=4:
 *
 * picocom.c
 *
 * simple dumb-terminal program. Helps you manually configure and test
 * stuff like modems, devices w. serial ports, etc.
 *
 * by Nick Patavalis (npat@efault.net)
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307
 * USA
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <signal.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <limits.h>
#include <sys/time.h>
#include <time.h>
#include <dirent.h>
#ifdef USE_FLOCK
#include <sys/file.h>
#endif
#ifdef LINENOISE
#include <libgen.h>
#endif

#define _GNU_SOURCE
#include <getopt.h>

#include "fdio.h"
#include "hexdump.h"
#include "rfc2217.h"
#include "split.h"
#include "term.h"
#ifdef LINENOISE
#include "linenoise-1.0/linenoise.h"
#endif

#include "custbaud.h"

#ifdef INOTIFY_SUPPORT
#include <poll.h>
#include <sys/inotify.h>
#endif

/**********************************************************************/

enum color_e {
    COLOR_NONE = -1,
    COLOR_BOLD = 256
};

/* parity modes names */
const char *parity_str[] = {
    [P_NONE] = "none",
    [P_EVEN] = "even",
    [P_ODD] = "odd",
    [P_MARK] = "mark",
    [P_SPACE] = "space",
    [P_ERROR] = "invalid parity mode",
};

/* flow control modes names */
const char *flow_str[] = {
    [FC_NONE] = "none",
    [FC_RTSCTS] = "RTS/CTS",
    [FC_XONXOFF] = "xon/xoff",
    [FC_OTHER] = "other",
    [FC_ERROR] = "invalid flow control mode",
};

/**********************************************************************/
typedef enum {
    TTY_TIMESTAMP_MODE_DISABLE,
    TTY_TIMESTAMP_MODE_RELATIVE,
    TTY_TIMESTAMP_MODE_ABSOLUTE,
    TTY_TIMESTAMP_MODE_NUM,
} tty_timestamp_mode_t;

static struct timeval tty_timestamp_relative_tv_ref;
static tty_timestamp_mode_t tty_timestamp_mode = TTY_TIMESTAMP_MODE_DISABLE;
static int tty_hexdump_mode = 0;
static size_t tty_hexdump_offset = 0;

/**********************************************************************/

/* str for rts/dtr */
#define RTS_STR     (rts_up ? "low" : "high")
#define DTR_STR     (dtr_up ? "low" : "high")

/* control-key to printable character (lowcase) */
#define KEYC(k) ((k) | 0x60)
/* printable character to control-key */
#define CKEY(c) ((c) & 0x1f)

#define KEY_EXIT        CKEY('x') /* exit picocom */
#define KEY_QUIT        CKEY('q') /* exit picocom without reseting port */
#define KEY_PULSE       CKEY('p') /* pulse DTR */
#define KEY_TOG_DTR     CKEY('o') /* toggle DTR */
#define KEY_TOG_RTS     CKEY('g') /* toggle RTS */
#define KEY_BAUD        CKEY('b') /* set baudrate */
#define KEY_BAUD_UP     CKEY('u') /* increase baudrate (up) */
#define KEY_BAUD_DN     CKEY('d') /* decrase baudrate (down) */
#define KEY_FLOW        CKEY('f') /* change flowcntrl mode */
#define KEY_PARITY      CKEY('y') /* change parity mode */
#define KEY_BITS        CKEY('i') /* change number of databits */
#define KEY_STOP        CKEY('j') /* change number of stopbits */
#define KEY_LECHO       CKEY('l') /* toggle local echo */
#define KEY_STATUS      CKEY('v') /* show program options */
#define KEY_HELP        CKEY('h') /* show help (same as [C-k]) */
#define KEY_SEP         CKEY('z') /* Separator */
#define KEY_KEYS        CKEY('k') /* show available command keys */
#define KEY_SEND        CKEY('s') /* send file */
#define KEY_RECEIVE     CKEY('r') /* receive file */
#define KEY_HEX         CKEY('e') /* write hex */
#define KEY_WRITE       CKEY('w') /* write string */
#define KEY_BREAK       CKEY('\\') /* break */
#define KEY_TIMESTAMP   CKEY('t') /* timestamp */
#define KEY_DUMP        CKEY('m') /* toggle received data hexdump */
#define KEY_CMD         CKEY('c') /* command mode */

/**********************************************************************/

/* implemented caracter mappings */
#define M_CRLF    (1 << 0)  /* map CR  --> LF */
#define M_CRCRLF  (1 << 1)  /* map CR  --> CR + LF */
#define M_IGNCR   (1 << 2)  /* map CR  --> <nothing> */
#define M_LFCR    (1 << 3)  /* map LF  --> CR */
#define M_LFCRLF  (1 << 4)  /* map LF  --> CR + LF */
#define M_IGNLF   (1 << 5)  /* map LF  --> <nothing> */
#define M_DELBS   (1 << 6)  /* map DEL --> BS */
#define M_BSDEL   (1 << 7)  /* map BS  --> DEL */
#define M_SPCHEX  (1 << 8)  /* map special chars --> hex */
#define M_TABHEX  (1 << 9)  /* map TAB --> hex */
#define M_CRHEX   (1 << 10)  /* map CR --> hex */
#define M_LFHEX   (1 << 11) /* map LF --> hex */
#define M_8BITHEX (1 << 12) /* map 8-bit chars --> hex */
#define M_NRMHEX  (1 << 13) /* map normal ASCII chars --> hex */
#define M_NULHEX  (1 << 14) /* map NUL --> hex */
#define M_NFLAGS 15

/* default character mappings */
#define M_I_DFL (M_IGNCR | M_LFCRLF)
#define M_O_DFL M_DELBS //(M_CRCRLF | M_LFCRLF | M_DELBS)
#define M_E_DFL (M_DELBS | M_CRCRLF)

/* character mapping names */
struct map_names_s {
    const char *name;
    int flag;
} map_names[] = {
    { "crlf", M_CRLF },
    { "crcrlf", M_CRCRLF },
    { "igncr", M_IGNCR },
    { "lfcr", M_LFCR },
    { "lfcrlf", M_LFCRLF },
    { "ignlf", M_IGNLF },
    { "delbs", M_DELBS },
    { "bsdel", M_BSDEL },
    { "spchex", M_SPCHEX },
    { "tabhex", M_TABHEX },
    { "crhex", M_CRHEX },
    { "lfhex", M_LFHEX },
    { "8bithex", M_8BITHEX },
    { "nrmhex", M_NRMHEX },
    { "nulhex", M_NULHEX },
    /* Sentinel */
    { NULL, 0 }
};

static int
parse_map (char *s)
{
    const char *m;
    char *t;
    int f, flags, i;

    flags = 0;
    while ( (t = strtok(s, ", \t")) ) {
        for (i=0; (m = map_names[i].name); i++) {
            if ( ! strcmp(t, m) ) {
                f = map_names[i].flag;
                break;
            }
        }
        if ( m ) flags |= f;
        else { flags = -1; break; }
        s = NULL;
    }

    return flags;
}


/**********************************************************************/

enum auto_connect_e {
    AUTO_CONNECT_DIRECT = 0,
    AUTO_CONNECT_NEW,
    AUTO_CONNECT_LATEST
};

struct picocom_options {
    char *port;
    int baud;
    enum flowcntrl_e flow;
    enum parity_e parity;
    int databits;
    int stopbits;
    int lecho;
    int noinit;
    int noreset;
    int hangup;
#if defined (UUCP_LOCK_DIR) || defined (USE_FLOCK)
    int nolock;
#endif
    unsigned char escape;
    int noescape;
    char send_cmd[128];
    char receive_cmd[128];
    int imap;
    int omap;
    int emap;
    char *log_filename;
    char *initstring;
    int exit_after;
    int exit;
    int lower_rts;
    int lower_dtr;
    int raise_rts;
    int raise_dtr;
    int quiet;
    enum auto_connect_e auto_connect;
    int no_reconnect;
    struct timespec txdelay;
    int color;
} opts = {
    .port = NULL,
    .baud = 115200,
    .flow = FC_NONE,
    .parity = P_NONE,
    .color = COLOR_BOLD,
    .databits = 8,
    .stopbits = 1,
    .lecho = 0,
    .noinit = 0,
    .noreset = 0,
    .hangup = 0,
#if defined (UUCP_LOCK_DIR) || defined (USE_FLOCK)
    .nolock = 0,
#endif
    .escape = CKEY('a'),
    .noescape = 0,
    .send_cmd = "sz -vv",
    .receive_cmd = "rz -vv -E",
    .imap = M_I_DFL,
    .omap = M_O_DFL,
    .emap = M_E_DFL,
    .log_filename = NULL,
    .initstring = NULL,
    .exit_after = -1,
    .exit = 0,
    .lower_rts = 0,
    .lower_dtr = 0,
    .raise_rts = 0,
    .raise_dtr = 0,
    .quiet = 0,
    .auto_connect = AUTO_CONNECT_DIRECT,
    .no_reconnect = 0,
    .txdelay = { 0, 0 },
};

int sig_exit = 0;

#define STI STDIN_FILENO
#define STO STDOUT_FILENO
#define STE STDERR_FILENO

int tty_fd = -1;
int log_fd = -1;
static int rfc_mode = 0;

static ssize_t port_read(int fd, void *buf, size_t len) { return rfc_mode ? rfc2217_read(fd, buf, len) : read(fd, buf, len); }
static ssize_t port_write(int fd, const void *buf, size_t len) { return rfc_mode ? rfc2217_write(fd, buf, len) : write(fd, buf, len); }

/* RTS and DTR are usually raised upon opening the serial port (at least
   as tested on Linux, OpenBSD and macOS, but FreeBSD behave different) */
int rts_up = 1;
int dtr_up = 1;

#define TTY_Q_SZ_MIN 256
#ifndef TTY_Q_SZ
#define TTY_Q_SZ 32768
#endif

struct tty_q {
    int sz;
    int len;
    unsigned char *buff;
} tty_q = {
    .sz = 0,
    .len = 0,
    .buff = NULL
};

#define STI_RD_SZ 16
#define TTY_RD_SZ 128

int tty_write_sz;

#define TTY_WRITE_SZ_DIV 10
#define TTY_WRITE_SZ_MIN 8

#define set_tty_write_sz(baud)                          \
    do {                                                \
        tty_write_sz = (baud) / TTY_WRITE_SZ_DIV;       \
        if ( tty_write_sz < TTY_WRITE_SZ_MIN )          \
            tty_write_sz = TTY_WRITE_SZ_MIN;            \
    } while (0)

/**********************************************************************/

static int
parse_color(const char *arg)
{
    if (strcasecmp(arg, "none") == 0) {
        return COLOR_NONE;
    } else if (strcasecmp(arg, "bold") == 0) {
        return COLOR_BOLD;
    } else if (strcasecmp(arg, "list") == 0) {
        return -2;
    } else {
        char *ep;
        long val = strtol(arg, &ep, 10);
        if (ep && *ep == '\0' && val >= 0 && val <= 255) {
            return (int)val;
        }
    }
    return -3;
}

static void
print_color_list(void)
{
    int i;
    printf("Available color values:\n");
    printf("  %-10s : %s\n", "none", "disable color");
    printf("  %-10s : %s\n", "bold", "default bold styling");
    printf("  %-10s : %s\n", "0..255", "ANSI 256-color palette (shown below)\n");
    printf("\n256-color palette:\n");
    for (i = 0; i < 256; i++) {
        printf("\x1b[38;5;%dm%3d\x1b[0m%c", i, i, (i % 16 == 15) ? '\n' : ' ');
    }
}

static int
color_fd_printf(int fd, const char *format, ...)
{
    va_list args;
    int len;

    if (opts.color != COLOR_NONE) {
        if (opts.color == COLOR_BOLD) {
            writen_ni(fd, "\x1b[1m", 4);
        } else if (opts.color >= 0 && opts.color <= 255) {
            char color_seq[32];
            int seq_len = snprintf(color_seq, sizeof(color_seq), "\x1b[38;5;%dm", opts.color);
            writen_ni(fd, color_seq, seq_len);
        }
    }

    va_start(args, format);
    len = fd_vprintf(fd, format, args);
    va_end(args);

    if (opts.color != COLOR_NONE) {
        writen_ni(fd, "\x1b[0m", 4);
    }

    return len;
}

static int
check_exit_keys(void)
{
    unsigned char c;
    int n;
    static int esc_state = 0;

    if (opts.exit) return 0;
    if (!isatty(STI)) return 0;

    fd_set rdset;
    struct timeval tv = {0, 0};
    FD_ZERO(&rdset);
    FD_SET(STI, &rdset);

    int r = select(STI + 1, &rdset, NULL, NULL, &tv);
    if (r > 0 && FD_ISSET(STI, &rdset)) {
        n = read(STI, &c, 1);
        if (n > 0) {
            if (esc_state == 0) {
                if (!opts.noescape && c == opts.escape) {
                    esc_state = 1;
                }
            } else {
                if (c == KEY_EXIT || c == KEY_QUIT) {
                    if (c == KEY_QUIT) {
                        opts.noreset = 1;
                    }
                    return 1;
                }
                esc_state = 0;
            }
        }
    }
    return 0;
}

#define fd_printf(...) color_fd_printf(__VA_ARGS__)

/**********************************************************************/

static int
pinfo(const char *format, ...)
{
    va_list args;
    int len;

    if ( opts.quiet ) {
        return 0;
    }
    if (opts.color != COLOR_NONE) {
        if (opts.color == COLOR_BOLD) {
            writen_ni(STO, "\x1b[1m", 4);
        } else if (opts.color >= 0 && opts.color <= 255) {
            char color_seq[32];
            int seq_len = snprintf(color_seq, sizeof(color_seq), "\x1b[38;5;%dm", opts.color);
            writen_ni(STO, color_seq, seq_len);
        }
    }
    va_start(args, format);
    len = fd_vprintf(STO, format, args);
    va_end(args);
    if (opts.color != COLOR_NONE) {
        writen_ni(STO, "\x1b[0m", 4);
    }

    return len;
}

/**********************************************************************/

#ifdef UUCP_LOCK_DIR

/* use HDB UUCP locks  .. see
 * <http://www.faqs.org/faqs/uucp-internals> for details
 */

char lockname[_POSIX_PATH_MAX] = "";

static int
uucp_lockname(const char *dir, const char *file)
{
    char *p, *cp;
    struct stat sb;

    if ( ! dir || *dir == '\0' || stat(dir, &sb) != 0 )
        return -1;

    /* cut-off initial "/dev/" from file-name */
    p = strchr(file + 1, '/');
    p = p ? p + 1 : (char *)file;
    /* replace '/'s with '_'s in what remains (after making a copy) */
    p = cp = strdup(p);
    do { if ( *p == '/' ) *p = '_'; } while(*p++);
    /* build lockname */
    snprintf(lockname, sizeof(lockname), "%s/LCK..%s", dir, cp);
    /* destroy the copy */
    free(cp);

    return 0;
}

static int
uucp_lock(void)
{
    int r, fd, pid;
    char buf[16];
    mode_t m;

    if ( lockname[0] == '\0' ) return 0;

    fd = open(lockname, O_RDONLY);
    if ( fd >= 0 ) {
        r = read(fd, buf, sizeof(buf));
        close(fd);
        /* if r == 4, lock file is binary (old-style) */
        pid = (r == 4) ? *(int *)buf : strtol(buf, NULL, 10);
        if ( pid > 0
             && kill((pid_t)pid, 0) < 0
             && errno == ESRCH ) {
            /* stale lock file */
            pinfo("\r\nRemoving stale lock: %s\r\n", lockname);
            sleep(1);
            unlink(lockname);
        } else {
            lockname[0] = '\0';
            errno = EEXIST;
            return -1;
        }
    }
    /* lock it */
    m = umask(022);
    fd = open(lockname, O_WRONLY|O_CREAT|O_EXCL, 0666);
    if ( fd < 0 ) { lockname[0] = '\0'; return -1; }
    umask(m);
    snprintf(buf, sizeof(buf), "%04d\n", getpid());
    write(fd, buf, strlen(buf));
    close(fd);

    return 0;
}

static int
uucp_unlock(void)
{
    if ( lockname[0] ) unlink(lockname);
    return 0;
}

#endif /* of UUCP_LOCK_DIR */

/**********************************************************************/

#define HEXBUF_SZ 256
#define HEXDELIM " \r;:-_.,/"

#define hexisdelim(c) ( strchr(HEXDELIM, (c)) != NULL )

char *autocomplete_common_ports(char *port);

static inline int
hex2byte (char c)
{
    int r;

    if ( c >= '0' && c <= '9' )
        r = c - '0';
    else if ( c >= 'A' && c <= 'F')
        r = c - 'A' + 10;
    else if ( c >= 'a' && c <= 'f' )
        r = c - 'a' + 10;
    else
        r = -1;

    return r;
}

static int
hex2bin(unsigned char *buf, int sz, const char *str)
{
    char c;
    int b0, b1;
    int i;

    i = 0;
    while (i < sz) {
        /* delimiter, end of string, or high nibble */
        c = *str++;
        if ( c == '\0' ) break;
        if ( hexisdelim(c) ) continue;
        b0 = hex2byte(c);
        if ( b0 < 0 ) return -1;
        /* low nibble */
        c = *str++;
        if ( c == '\0' ) return -1;
        b1 = hex2byte(c);
        if ( b1 < 0 ) return -1;
        /* pack byte */
        buf[i++] = (unsigned char)b0 << 4 | (unsigned char)b1;
    }

    return i;
}

static int
str2cstr(char *buf, int sz, const char *str)
{
    int i, n;
    for (i=0,n=0; n<sz; ++i,++n) {
        if (str[i] == '\0') {
            break;
        } else if (str[i] == '\\') {
            if (str[++i] == '\0')
                break;
            switch (str[i]) {
                case 'a':  buf[n] = '\a'; break;      // \a     07    Alert (Beep, Bell) (added in C89)[1]
                case 'b':  buf[n] = '\b'; break;      // \b     08    Backspace
                case 'e':  buf[n] = '\e'; break;      // \e     1B    Escape character
                case 'f':  buf[n] = '\f'; break;      // \f     0C    Formfeed Page Break
                case 'n':  buf[n] = '\n'; break;      // \n     0A    Newline (Line Feed); see notes below
                case 'r':  buf[n] = '\r'; break;      // \r     0D    Carriage Return
                case 't':  buf[n] = '\t'; break;      // \t     09    Horizontal Tab
                case 'v':  buf[n] = '\v'; break;      // \v     0B    Vertical Tab
                case '\\': buf[n] = '\\'; break;      // \\     5C    Backslash
                case '\'': buf[n] = '\''; break;      // \'     27    Apostrophe or single quotation mark
                case '"':  buf[n] = '\"'; break;      // \"     22    Double quotation mark
                case '?':  buf[n] = '\?'; break;      // \?     3F    Question mark (used to avoid trigraphs)
                case 'x':                             // \xhh   any   The byte whose numerical value is given by hh… interpreted as a hexadecimal number
                    if (str[++i] == '\0') {break;} buf[n] = hex2byte(str[i]) << 4;
                    if (str[++i] == '\0') {break;} buf[n] = buf[n] | hex2byte(str[i]);
                    break;
                default: break;
            }
            if (str[i] == '\0')
                break;
        } else {
            buf[n] = str[i];
        }
    }
    buf[n] = '\0';
    return n;
}

/**********************************************************************/

#ifndef LINENOISE

static char *
read_filename (void)
{
    char fname[_POSIX_PATH_MAX];
    int r;

    fd_printf(STO, "\r\n*** file: ");
    r = fd_readline(STI, STO, fname, sizeof(fname));
    fd_printf(STO, "\r\n");
    if ( r < 0 )
        return NULL;
    else
        return strdup(fname);
}

static int
read_baud (void)
{
    char baudstr[9], *ep;
    int baud = -1, r;

    do {
        fd_printf(STO, "\r\n*** baud: ");
        r = fd_readline(STI, STO, baudstr, sizeof(baudstr));
        fd_printf(STO, "\r\n");
        if ( r < 0 )
            break;
        baud = strtol(baudstr, &ep, 0);
        if ( ! ep || *ep != '\0' || ! term_baud_ok(baud) || baud == 0 ) {
            fd_printf(STO, "*** Invalid baudrate!");
            baud = -1;
        }
    } while (baud < 0);

    return baud;
}

static int
read_hex (unsigned char *buff, int sz)
{
    char hexstr[256];
    int r, n;

    do {
        fd_printf(STO, "\r\n*** hex: ");
        r = fd_readline(STI, STO, hexstr, sizeof(hexstr));
        fd_printf(STO, "\r\n");
        if ( r < 0 ) {
            n = 0;
            break;
        }
        n = hex2bin(buff, sz, hexstr);
        if ( n < 0 )
            fd_printf(STO, "*** Invalid hex!");
    } while (n < 0);

    return n;
}

#else /* LINENOISE defined */

static void
file_completion_cb (const char *buf, linenoiseCompletions *lc)
{
    DIR *dirp;
    struct dirent *dp;
    char *basec, *basen, *dirc, *dirn;
    int baselen, dirlen, namelen;
    char *fullpath;
    struct stat filestat;

    basec = strdup(buf);
    dirc = strdup(buf);
    dirn = dirname(dirc);
    dirlen = strlen(dirn);
    basen = basename(basec);
    baselen = strlen(basen);
    dirp = opendir(dirn);

    if (dirp) {
        while ((dp = readdir(dirp)) != NULL) {
            namelen = strlen(dp->d_name);
            if (strncmp(basen, dp->d_name, baselen) == 0) {
                /* add 2 extra bytes for possible / in middle & at end */
                fullpath = (char *) malloc(namelen + dirlen + 3);
                memcpy(fullpath, dirn, dirlen + 1);
                if (fullpath[dirlen-1] != '/')
                    strcat(fullpath, "/");
                strncat(fullpath, dp->d_name, namelen);
                if (stat(fullpath, &filestat) == 0) {
                    if (S_ISDIR(filestat.st_mode)) {
                        strcat(fullpath, "/");
                    }
                    linenoiseAddCompletion(lc,fullpath);
                }
                free(fullpath);
            }
        }

        closedir(dirp);
    }
    free(basec);
    free(dirc);
}

static char *history_file_path = NULL;

static void
init_history (void)
{
    char *home_directory;
    int home_directory_len;

    home_directory = getenv("HOME");
    if (home_directory) {
        home_directory_len = strlen(home_directory);
        history_file_path = malloc(home_directory_len + 2 + strlen(HISTFILE));
        memcpy(history_file_path, home_directory, home_directory_len + 1);
        if (home_directory[home_directory_len - 1] != '/') {
            strcat(history_file_path, "/");
        }
        strcat(history_file_path, HISTFILE);
        linenoiseHistoryLoad(history_file_path);
    }
}

static void
cleanup_history (void)
{
    if (history_file_path) {
        free(history_file_path);
        history_file_path = NULL;
    }
}

static void
add_history (char *fname)
{
    linenoiseHistoryAdd(fname);
    if (history_file_path)
        linenoiseHistorySave(history_file_path);
}

static char *
read_filename (void)
{
    char *fname;
    linenoiseSetCompletionCallback(file_completion_cb);
    fd_printf(STO, "\r\n");
    fname = linenoise("*** file: ");
    fd_printf(STO, "\r");
    linenoiseSetCompletionCallback(NULL);
    if (fname != NULL)
        add_history(fname);
    return fname;
}

static int
read_baud (void)
{
    char *baudstr, *ep;
    int baud = -1;

    do {
        fd_printf(STO, "\r\n");
        baudstr = linenoise("*** baud: ");
        fd_printf(STO, "\r");
        if ( baudstr == NULL )
            break;
        baud = strtol(baudstr, &ep, 0);
        if ( ! ep || *ep != '\0' || ! term_baud_ok(baud) || baud == 0 ) {
            fd_printf(STO, "*** Invalid baudrate!");
            baud = -1;
        }
        free(baudstr);
    } while (baud < 0);

    if (baudstr != NULL)
        add_history(baudstr);

    return baud;
}

static int
read_hex (unsigned char *buff, int sz)
{
    char *hexstr;
    int n = 0;

    do {
        fd_printf(STO, "\r\n");
        hexstr = linenoise("*** hex: ");
        fd_printf(STO, "\r");
        if ( hexstr == NULL )
            break;
        n = hex2bin(buff, sz, hexstr);
        if ( n < 0 )
            fd_printf(STO, "*** Invalid hex!");
        else if (n > 0)
            add_history(hexstr);
        free(hexstr);
    } while (n < 0);

    return n;
}

static int
read_str (char *buff, int sz)
{
    char *str;
    int n = 0;

    fd_printf(STO, "\r\n");
    str = linenoise("*** str: ");
    fd_printf(STO, "\r");
    if ( str != NULL ) {
        n = str2cstr(buff, sz, str);
        add_history(str);
        free(str);
    }

    return n;
}

#endif /* of ifndef LINENOISE */

static int toggle_dtr(void)
{
    int r;

    if (rfc_mode) r = rfc2217_set_dtr(tty_fd, !dtr_up);
    else if ( dtr_up ) r = term_lower_dtr(tty_fd); else r = term_raise_dtr(tty_fd);
    if ( r >= 0 )
        dtr_up = ! dtr_up;

    return dtr_up;
}

static int toggle_rts(void)
{
    int r;

    if (rfc_mode) r = rfc2217_set_rts(tty_fd, !rts_up);
    else if ( rts_up ) r = term_lower_rts(tty_fd); else r = term_raise_rts(tty_fd);
    if ( r >= 0 )
        rts_up = ! rts_up;

    return rts_up;
}

static void cmd_help(void)
{
    fd_printf(STO, "*** [C-%c] : Command\r\n", KEYC(KEY_CMD));
    fd_printf(STO, "            ┕ pwm rts/dtr [stop/freq_hz] [high_ratio(1/2)]\r\n");
}

static void cmd_completion_cb (const char *buf, linenoiseCompletions *lc)
{
    const char *cmds_table[] = {
        "pwm rts 5 1/2",
        "pwm rts stop",
        "pwm dtr 5 1/2",
        "pwm dtr stop",
    };

    for (int i=0; i<sizeof(cmds_table)/sizeof(cmds_table[0]); ++i)
    {
        if (memcmp(cmds_table[i], buf, strlen(buf)) == 0)
            linenoiseAddCompletion(lc, cmds_table[i]);
    }
}

typedef struct {
    timer_t timer_id;
    int ratio_high_level;
    int ratio_all_level;
    int ratio_index;
    void (*sigev_notify_func)(union sigval);
} cmd_pwm_ctrl_t;

static void cmd_pwm_timer_rts_handler(union sigval v);
static void cmd_pwm_timer_dtr_handler(union sigval v);

static cmd_pwm_ctrl_t pwm_rts_ctrl = {NULL, 1, 2, 0, cmd_pwm_timer_rts_handler};
static cmd_pwm_ctrl_t pwm_dtr_ctrl = {NULL, 1, 2, 0, cmd_pwm_timer_dtr_handler};

static void cmd_pwm_timer_handler(cmd_pwm_ctrl_t *c)
{
    c->ratio_index++;
    if (c->ratio_index == c->ratio_high_level)
    {
        if (c == &pwm_rts_ctrl)
        {
            if (rfc_mode) rfc2217_set_rts(tty_fd, 1); else term_raise_rts(tty_fd);
            rts_up = 1;
        }
        else
        {
            if (rfc_mode) rfc2217_set_dtr(tty_fd, 1); else term_raise_dtr(tty_fd);
            dtr_up = 1;
        }
    }
    else if (c->ratio_index >= c->ratio_all_level)
    {
        c->ratio_index = 0;

        if (c == &pwm_rts_ctrl)
        {
            if (rfc_mode) rfc2217_set_rts(tty_fd, 0); else term_lower_rts(tty_fd);
            rts_up = 0;
        }
        else
        {
            if (rfc_mode) rfc2217_set_dtr(tty_fd, 0); else term_lower_dtr(tty_fd);
            dtr_up = 0;
        }
    }
}

static void cmd_pwm_timer_rts_handler(union sigval v)
{
    cmd_pwm_timer_handler(&pwm_rts_ctrl);
}

static void cmd_pwm_timer_dtr_handler(union sigval v)
{
    cmd_pwm_timer_handler(&pwm_dtr_ctrl);
}

static void cmd_pwm_rts_dtr(bool is_rts, float freq_hz, int ratio_high_level, int ratio_all_level)
{
    cmd_pwm_ctrl_t *c = is_rts ? &pwm_rts_ctrl : &pwm_dtr_ctrl;

    c->ratio_high_level = ratio_high_level;
    c->ratio_all_level = ratio_all_level;
    c->ratio_index = 0;

    // if does not create the timer, create it.
    if (c->timer_id == NULL)
    {
        struct sigevent evp; 
        memset(&evp, 0, sizeof(struct sigevent));
        evp.sigev_value.sival_int = 1; // passt to handler
        evp.sigev_notify = SIGEV_THREAD;
        evp.sigev_notify_function = c->sigev_notify_func;
        timer_create(CLOCK_REALTIME, &evp, &c->timer_id);
    }

    // start timer (0 to pause)
    struct itimerspec it; 
    it.it_interval.tv_sec = 0;
    it.it_interval.tv_nsec = freq_hz ? (1000 * 1000 * 1000 / ratio_all_level / freq_hz) : 0;
    it.it_value.tv_sec = 0;
    it.it_value.tv_nsec = freq_hz ? 1 : 0;
    timer_settime(c->timer_id, 0, &it, NULL);

    if (freq_hz)
        fd_printf(STO, "*** PWM %s: Freq=%.3fhz HighRatio=%d/%d ***\r\n", is_rts?"RTS":"DTR", freq_hz, ratio_high_level, ratio_all_level);
    else
        fd_printf(STO, "*** PWM %s: stop ***\r\n", is_rts?"RTS":"DTR");
}

static void
read_exec_cmd (void)
{
    char *cmdstr;
    bool ok = false;

    linenoiseSetCompletionCallback(cmd_completion_cb);
    fd_printf(STO, "\r\n");
    cmdstr = linenoise("*** cmd: ");
    fd_printf(STO, "\r");
    linenoiseSetCompletionCallback(NULL);
    if ( cmdstr == NULL ) {
        return;
    }
    add_history(cmdstr);

    int argc = 0;
    char *argv[32];
    char *p2 = strtok(cmdstr, " ");
    while (p2 && argc < 32-1)
    {
        argv[argc++] = p2;
        p2 = strtok(0, " ");
    }
    argv[argc] = 0;

    if (argc > 0)
    {
        if (strcasecmp("pwm", argv[0]) == 0)
        {
            if (argc > 1) // rts, dtr
            {
                bool is_rts = (strcasecmp("rts", argv[1]) == 0);
                bool is_dtr = (strcasecmp("dtr", argv[1]) == 0);
                if (is_rts || is_dtr)
                {
                    float freq_hz = 5;
                    int ratio_high_level = 1;
                    int ratio_all_level  = 2;
                    if (argc > 2) // stop, freq_hz
                    {
                        if (strcasecmp("stop", argv[2]) == 0)
                            freq_hz = 0;
                        else
                            freq_hz = strtof(argv[2], NULL);
                        if (argc > 3) // high ratio
                        {
                            char *p_str_ratio_high_level = strtok(argv[3], "/");
                            char *p_str_ratio_all_level  = strtok(0, "/");
                            if (p_str_ratio_high_level && p_str_ratio_all_level)
                            {
                                ratio_high_level = strtol(p_str_ratio_high_level, 0, 0);
                                ratio_all_level = strtol(p_str_ratio_all_level, 0, 0);
                            }
                        }
                    }
                    cmd_pwm_rts_dtr(is_rts, freq_hz, ratio_high_level, ratio_all_level);
                    ok = true;
                }
            }
        }
    }

    if(!ok)
        cmd_help();

    free(cmdstr);
}
/**********************************************************************/

static void
cleanup (int drain, int noreset, int hup)
{
    if ( tty_fd >= 0 ) {
        /* Print msg if they fail? Can't do anything, anyway... */
        if ( drain && !rfc_mode )
            term_drain(tty_fd);
        if (rfc_mode) rfc2217_flush(tty_fd, 1); else term_flush(tty_fd);
        /* term_flush does not work with some drivers. If we try to
           drain or even close the port while there are still data in
           it's output buffers *and* flow-control is enabled we may
           block forever. So we "fake" a flush, by temporarily setting
           f/c to none, waiting for any data in the output buffer to
           drain, and then resetting f/c to it's original setting. If
           the real flush above does works, then the fake one should
           amount to instantaneously switching f/c to none and then
           back to its proper setting. */
        if ( !rfc_mode && opts.flow != FC_NONE ) term_fake_flush(tty_fd);
        if ( !rfc_mode ) { term_set_hupcl(tty_fd, !noreset || hup); term_apply(tty_fd, 1); }
        if ( noreset ) {
            pinfo("Skipping tty reset...\r\n");
            if (!rfc_mode) term_erase(tty_fd);
#ifdef USE_FLOCK
            /* Explicitly unlock tty_fd before exiting. See
               comments in term.c/term_exitfunc() for more. */
            flock(tty_fd, LOCK_UN);
#endif
            if (rfc_mode) rfc2217_close(tty_fd); else close(tty_fd);
            tty_fd = -1;
        } else if (rfc_mode) {
            /* RFC2217 sockets have no termios reset path, but must still be
               closed explicitly before process exit. */
            rfc2217_close(tty_fd);
            tty_fd = -1;
        }
    }

#ifdef LINENOISE
    cleanup_history();
#endif
#ifdef UUCP_LOCK_DIR
    uucp_unlock();
#endif
    if ( opts.initstring ) {
        free(opts.initstring);
        opts.initstring = NULL;
    }
    if ( tty_q.buff ) {
        free(tty_q.buff);
        tty_q.buff = NULL;
    }
    free(opts.port);
    if (opts.log_filename) {
        free(opts.log_filename);
        close(log_fd);
    }
}

static void
fatal (const char *format, ...)
{
    va_list args;

    if (opts.color != COLOR_NONE) {
        if (opts.color == COLOR_BOLD) {
            writen_ni(STE, "\x1b[1m", 4);
        } else if (opts.color >= 0 && opts.color <= 255) {
            char color_seq[32];
            int seq_len = snprintf(color_seq, sizeof(color_seq), "\x1b[38;5;%dm", opts.color);
            writen_ni(STE, color_seq, seq_len);
        }
    }

    writen_ni(STE, "\r\nFATAL: ", 9);
    va_start(args, format);
    fd_vprintf(STE, format, args);
    va_end(args);
    writen_ni(STE, "\r\n", 2);

    if (opts.color != COLOR_NONE) {
        writen_ni(STE, "\x1b[0m", 4);
    }

    cleanup(0 /* drain */, opts.noreset, opts.hangup);

    exit(EXIT_FAILURE);
}

/**********************************************************************/

/* maximum number of chars that can replace a single characted
   due to mapping */
#define M_MAXMAP 32

static int
map2hex (char *b, char c)
{
    const char *hexd = "0123456789ABCDEF";
    return sprintf(b, "\x1B[90m" "{\\x%C%C}" "\x1B[0m", hexd[(unsigned char)c >> 4], hexd[(unsigned char)c & 0x0f]);
}

static int
do_timestamp (char *b, char c)
{
    int n = 0;

    if(tty_timestamp_mode)
    {
        static char pc = '\n';

        if ( (pc=='\n') ) //|| ((pc=='\r') && (c!='\n')) )
        {
            struct timeval tv;

            gettimeofday(&tv, NULL);

            if (tty_timestamp_mode == TTY_TIMESTAMP_MODE_RELATIVE)
            {
                unsigned int diff_sec, diff_msec;

                diff_sec = tv.tv_sec - tty_timestamp_relative_tv_ref.tv_sec;
                if(tv.tv_usec/1000 < tty_timestamp_relative_tv_ref.tv_usec/1000)
                {
                    diff_sec--;
                    diff_msec = (1000 + (tv.tv_usec/1000)) - (tty_timestamp_relative_tv_ref.tv_usec/1000);
                }
                else
                {
                    diff_msec = (tv.tv_usec - tty_timestamp_relative_tv_ref.tv_usec) / 1000;
                }

                // timestamp as mm:ss.zzz
                n = sprintf(b, "\x1B[90m" "%02d:%02d.%03d  " "\x1B[0m", diff_sec/60, diff_sec%60, diff_msec);

            }
            else if (tty_timestamp_mode == TTY_TIMESTAMP_MODE_ABSOLUTE)
            {
                time_t curtime = tv.tv_sec;
                struct tm *now = localtime(&curtime);

                // timestamp as MM/DD hh:mm:ss.zzz
                n = sprintf(b, "\x1B[90m" "%02d/%02d %02d:%02d:%02d.%03d  " "\x1B[0m", now->tm_mon+1, now->tm_mday, now->tm_hour, now->tm_min, now->tm_sec, (int)(tv.tv_usec/1000));
            }
        }

        pc = c;
    }

    //b[n++] = c;

    return n;
}

static int
do_map (char *b, int map, char c)
{
    int n = -1;

    switch (c) {
    case '\x7f':
        /* DEL mappings */
        if ( map & M_DELBS ) {
            b[0] = '\x08'; n = 1;
        }
        break;
    case '\x08':
        /* BS mappings */
        if ( map & M_BSDEL ) {
            b[0] = '\x7f'; n = 1;
        }
        break;
    case '\x0d':
        /* CR mappings */
        if ( map & M_CRLF ) {
            b[0] = '\x0a'; n = 1;
        } else if ( map & M_CRCRLF ) {
            b[0] = '\x0d'; b[1] = '\x0a'; n = 2;
        } else if ( map & M_IGNCR ) {
            n = 0;
        } else if ( map & M_CRHEX ) {
            n = map2hex(b, c);
        }
        break;
    case '\x0a':
        /* LF mappings */
        if ( map & M_LFCR ) {
            b[0] = '\x0d'; n = 1;
        } else if ( map & M_LFCRLF ) {
            b[0] = '\x0d'; b[1] = '\x0a'; n = 2;
        } else if ( map & M_IGNLF ) {
            n = 0;
        } else if ( map & M_LFHEX ) {
            n = map2hex(b, c);
        }
        break;
    case '\x09':
        /* TAB mappings */
        if ( map & M_TABHEX ) {
            n = map2hex(b,c);
        }
        break;
    case '\x00':
        /* NULL mappings */
        if ( map & M_NULHEX ) {
            n = map2hex(b,c);
        }
        break;
    default:
        break;
    }

    if ( n < 0 && map & M_SPCHEX ) {
        if ( c == '\x7f' || ( (unsigned char)c < 0x20
                              && c != '\x08' // Backspace
                              && c != '\x09'
                              && c != '\x0a'
                              && c != '\x0d'
                              && c != '\x1b' // ESC for Color
                              ) ) {
            n = map2hex(b,c);
        }
    }
    if ( n < 0 && map & M_8BITHEX ) {
        if ( c & 0x80 ) {
            n = map2hex(b,c);
        }
    }
    if ( n < 0 && map & M_NRMHEX ) {
        if ( (unsigned char)c >= 0x20 && (unsigned char)c < 0x7f ) {
            n = map2hex(b,c);
        }
    }
    if ( n < 0 ) {
        b[0] = c; n = 1;
    }

    assert(n >= 0 && n <= M_MAXMAP);

    return n;
}

static void
map_and_write (int fd, int map, char c)
{
    char b[M_MAXMAP];
    int n;

    n = do_map(b, map, c);
    if ( n )
        if ( writen_ni(fd, b, n) < n )
            fatal("write to stdout failed: %s", strerror(errno));
}

/**********************************************************************/

static int
baud_up (int baud)
{
    return term_baud_up(baud);
}

static int
baud_down (int baud)
{
    int nb;
    nb = term_baud_down(baud);
    if (nb == 0)
        nb = baud;
    return nb;
}

static enum flowcntrl_e
flow_next (enum flowcntrl_e flow)
{
    switch(flow) {
    case FC_NONE:
        flow = FC_RTSCTS;
        break;
    case FC_RTSCTS:
        flow = FC_XONXOFF;
        break;
    case FC_XONXOFF:
        flow = FC_NONE;
        break;
    default:
        flow = FC_NONE;
        break;
    }

    return flow;
}

static enum parity_e
parity_next (enum parity_e parity)
{
    switch(parity) {
    case P_NONE:
        parity = P_EVEN;
        break;
    case P_EVEN:
        parity = P_ODD;
        break;
    case P_ODD:
        parity = P_NONE;
        break;
    default:
        parity = P_NONE;
        break;
    }

    return parity;
}

static int
bits_next (int bits)
{
    bits++;
    if (bits > 8) bits = 5;

    return bits;
}

static int
stopbits_next (int bits)
{
    bits++;
    if (bits > 2) bits = 1;

    return bits;
}

/**********************************************************************/

#define statpf(...) \
    do { if (! quiet) fd_printf(__VA_ARGS__); } while(0)

static int
show_status (int quiet)
{
    int baud, bits, stopbits, mctl;
    enum flowcntrl_e flow;
    enum parity_e parity;
    int mismatch = 0;

    if (rfc_mode) {
        baud = rfc2217_get_baudrate(tty_fd); flow = rfc2217_get_flow(tty_fd);
        parity = rfc2217_get_parity(tty_fd); bits = rfc2217_get_databits(tty_fd); stopbits = rfc2217_get_stopbits(tty_fd);
    } else {
        term_refresh(tty_fd); baud = term_get_baudrate(tty_fd, NULL); flow = term_get_flowcntrl(tty_fd);
        parity = term_get_parity(tty_fd); bits = term_get_databits(tty_fd); stopbits = term_get_stopbits(tty_fd);
    }

    statpf(STO, "\r\n");

    if ( baud != opts.baud ) {
        mismatch++;
        statpf(STO, "*** baud: %d (%d)\r\n", opts.baud, baud);
    } else {
        statpf(STO, "*** baud: %d\r\n", opts.baud);
    }
    if ( flow != opts.flow ) {
        mismatch++;
        statpf(STO, "*** flow: %s (%s)\r\n",
                  flow_str[opts.flow], flow_str[flow]);
    } else {
        statpf(STO, "*** flow: %s\r\n", flow_str[opts.flow]);
    }
    if ( parity != opts.parity ) {
        mismatch++;
        statpf(STO, "*** parity: %s (%s)\r\n",
                  parity_str[opts.parity], parity_str[parity]);
    } else {
        statpf(STO, "*** parity: %s\r\n", parity_str[opts.parity]);
    }
    if ( bits != opts.databits ) {
        mismatch++;
        statpf(STO, "*** databits: %d (%d)\r\n", opts.databits, bits);
    } else {
        statpf(STO, "*** databits: %d\r\n", opts.databits);
    }
    if ( stopbits != opts.stopbits ) {
        mismatch++;
        statpf(STO, "*** stopbits: %d (%d)\r\n", opts.stopbits, stopbits);
    } else {
        statpf(STO, "*** stopbits: %d\r\n", opts.stopbits);
    }

    mctl = rfc_mode ? rfc2217_get_mctl(tty_fd) : term_get_mctl(tty_fd);
    if (mctl >= 0 && mctl != MCTL_UNAVAIL) {
        if ( ((mctl & MCTL_DTR) ? 1 : 0) == dtr_up ) {
            statpf(STO, "*** dtr: %s\r\n", DTR_STR);
        } else {
            mismatch++;
            statpf(STO, "*** dtr: %s (%s)\r\n",
                   DTR_STR, (mctl & MCTL_DTR) ? "up" : "down");
        }
        if ( ((mctl & MCTL_RTS) ? 1 : 0) == rts_up ) {
            statpf(STO, "*** rts: %s\r\n", RTS_STR);
        } else {
            mismatch++;
            statpf(STO, "*** rts: %s (%s)\r\n",
                   RTS_STR, (mctl & MCTL_RTS) ? "up" : "down");
        }
        statpf(STO, "*** mctl: ");
        statpf(STO, "DTR:%c DSR:%c DCD:%c RTS:%c CTS:%c RI:%c\r\n",
               (mctl & MCTL_DTR) ? '1' : '0',
               (mctl & MCTL_DSR) ? '1' : '0',
               (mctl & MCTL_DCD) ? '1' : '0',
               (mctl & MCTL_RTS) ? '1' : '0',
               (mctl & MCTL_CTS) ? '1' : '0',
               (mctl & MCTL_RI) ? '1' : '0');
    } else {
        statpf(STO, "*** dtr: %s\r\n", DTR_STR);
        statpf(STO, "*** rts: %s\r\n", RTS_STR);
    }

    return mismatch;
}

#undef statpf

/**********************************************************************/

static void
format_map (char *buf, size_t size, int flags)
{
    int i;
    size_t len = 0;
    buf[0] = '\0';
    for (i = 0; i < M_NFLAGS; i++) {
        if ( flags & (1 << i) ) {
            int written = snprintf(buf + len, size - len, "%s,", map_names[i].name);
            if (written > 0) {
                len += written;
            }
        }
    }
}

static int
visual_width(const char *s)
{
    int len = 0;
    while (*s) {
        if ((unsigned char)s[0] == 0xe2 && (unsigned char)s[1] == 0x94 && (unsigned char)s[2] == 0x94) {
            len += 1;
            s += 3;
        } else {
            len += 1;
            s += 1;
        }
    }
    return len;
}

static void
show_keys()
{
#ifndef NO_HELP
    char left[30][80];
    int left_len = 0;
    char right[30][256];
    int right_len = 0;
    int cols = 80;
    int i;

#ifdef TIOCGWINSZ
    struct winsize w;
    if (ioctl(STO, TIOCGWINSZ, &w) == 0 && w.ws_col > 0) {
        cols = w.ws_col;
    } else if (ioctl(STI, TIOCGWINSZ, &w) == 0 && w.ws_col > 0) {
        cols = w.ws_col;
    }
#endif

    snprintf(left[left_len++], 80, "*** Commands (all prefixed by [C-%c])", KEYC(opts.escape));
    snprintf(left[left_len++], 80, "*** [C-%c] Exit picocom", KEYC(KEY_EXIT));
    snprintf(left[left_len++], 80, "*** [C-%c] Exit without resetting serial port", KEYC(KEY_QUIT));
    snprintf(left[left_len++], 80, "*** [C-%c] Set baudrate", KEYC(KEY_BAUD));
    snprintf(left[left_len++], 80, "*** [C-%c] Increase baudrate (baud-up)", KEYC(KEY_BAUD_UP));
    snprintf(left[left_len++], 80, "*** [C-%c] Decrease baudrate (baud-down)", KEYC(KEY_BAUD_DN));
    snprintf(left[left_len++], 80, "*** [C-%c] Change number of databits", KEYC(KEY_BITS));
    snprintf(left[left_len++], 80, "*** [C-%c] Change number of stopbits", KEYC(KEY_STOP));
    snprintf(left[left_len++], 80, "*** [C-%c] Change flow-control mode", KEYC(KEY_FLOW));
    snprintf(left[left_len++], 80, "*** [C-%c] Change parity mode", KEYC(KEY_PARITY));
    snprintf(left[left_len++], 80, "*** [C-%c] Pulse DTR", KEYC(KEY_PULSE));
    snprintf(left[left_len++], 80, "*** [C-%c] Toggle DTR", KEYC(KEY_TOG_DTR));
    snprintf(left[left_len++], 80, "*** [C-%c] Toggle RTS", KEYC(KEY_TOG_RTS));
    snprintf(left[left_len++], 80, "*** [C-%c] Send break", KEYC(KEY_BREAK));
    snprintf(left[left_len++], 80, "*** [C-%c] Toggle timestamp", KEYC(KEY_TIMESTAMP));
    snprintf(left[left_len++], 80, "*** [C-%c] Toggle received data hexdump", KEYC(KEY_DUMP));
    snprintf(left[left_len++], 80, "*** [C-%c] Toggle local echo", KEYC(KEY_LECHO));
    snprintf(left[left_len++], 80, "*** [C-%c] Write hex (11 AA FF, 11AAFF, 11:AA:FF)", KEYC(KEY_HEX));
    snprintf(left[left_len++], 80, "*** [C-%c] Write string (abc\\n, \\x11\\xAA\\xFF)", KEYC(KEY_WRITE));
    snprintf(left[left_len++], 80, "*** [C-%c] Send file", KEYC(KEY_SEND));
    snprintf(left[left_len++], 80, "*** [C-%c] Receive file", KEYC(KEY_RECEIVE));
    snprintf(left[left_len++], 80, "*** [C-%c] Show port settings", KEYC(KEY_STATUS));
    snprintf(left[left_len++], 80, "*** [C-%c] Show this message", KEYC(KEY_HELP));
    snprintf(left[left_len++], 80, "*** [C-%c] Separator", KEYC(KEY_SEP));
    snprintf(left[left_len++], 80, "*** [C-%c] Command", KEYC(KEY_CMD));
    snprintf(left[left_len++], 80, "          \xe2\x94\x94 pwm rts/dtr [stop/hz] [duty(1/2)]");

    snprintf(right[right_len++], 256, "* Status");
    snprintf(right[right_len++], 256, "* port         %s", opts.port ? opts.port : "(null)");
    snprintf(right[right_len++], 256, "* flowcontrol  %s", flow_str[opts.flow]);
    snprintf(right[right_len++], 256, "* baudrate     %d", opts.baud);
    snprintf(right[right_len++], 256, "* parity       %s", parity_str[opts.parity]);
    snprintf(right[right_len++], 256, "* databits     %d", opts.databits);
    snprintf(right[right_len++], 256, "* stopbits     %d", opts.stopbits);
    snprintf(right[right_len++], 256, "* txdelay      %ld ns", opts.txdelay.tv_nsec);
    if ( opts.noescape ) {
        snprintf(right[right_len++], 256, "* escape       none");
    } else {
        snprintf(right[right_len++], 256, "* escape       C-%c", KEYC(opts.escape));
    }
    snprintf(right[right_len++], 256, "* local echo   %s", opts.lecho ? "yes" : "no");
    snprintf(right[right_len++], 256, "* noinit       %s", opts.noinit ? "yes" : "no");
    snprintf(right[right_len++], 256, "* noreset      %s", opts.noreset ? "yes" : "no");
    snprintf(right[right_len++], 256, "* hangup       %s", opts.hangup ? "yes" : "no");
#if defined (UUCP_LOCK_DIR) || defined (USE_FLOCK)
    snprintf(right[right_len++], 256, "* nolock       %s", opts.nolock ? "yes" : "no");
#endif
    snprintf(right[right_len++], 256, "* send_cmd     %s", (opts.send_cmd[0] == '\0') ? "disabled" : opts.send_cmd);
    snprintf(right[right_len++], 256, "* receive_cmd  %s", (opts.receive_cmd[0] == '\0') ? "disabled" : opts.receive_cmd);

    char map_buf[128];
    format_map(map_buf, sizeof(map_buf), opts.imap);
    snprintf(right[right_len++], 256, "* imap         %s", map_buf);
    format_map(map_buf, sizeof(map_buf), opts.omap);
    snprintf(right[right_len++], 256, "* omap         %s", map_buf);
    format_map(map_buf, sizeof(map_buf), opts.emap);
    snprintf(right[right_len++], 256, "* emap         %s", map_buf);

    snprintf(right[right_len++], 256, "* logfile      %s", opts.log_filename ? opts.log_filename : "none");
    if ( opts.initstring ) {
        snprintf(right[right_len++], 256, "* initstring len  %lu bytes", (unsigned long)strlen(opts.initstring));
    } else {
        snprintf(right[right_len++], 256, "* initstring   none");
    }
    if (opts.exit_after < 0) {
        snprintf(right[right_len++], 256, "* exit_after   not set");
    } else {
        snprintf(right[right_len++], 256, "* exit_after   %d ms", opts.exit_after);
    }
    snprintf(right[right_len++], 256, "* exit         %s", opts.exit ? "yes" : "no");
    snprintf(right[right_len++], 256, "* RTS          %s level", RTS_STR);
    snprintf(right[right_len++], 256, "* DTR          %s level", DTR_STR);

    int max_len = (left_len > right_len) ? left_len : right_len;
    int left_max = 0;
    for (i = 0; i < left_len; i++) {
        int w = visual_width(left[i]);
        if (w > left_max) {
            left_max = w;
        }
    }
    int align_col = left_max + 2;

    fd_printf(STO, "\r\n");
    for (i = 0; i < max_len; i++) {
        char combined[512] = {0};
        
        if (i < left_len) {
            strcpy(combined, left[i]);
            int v_w = visual_width(left[i]);
            int padding = align_col - v_w;
            if (padding < 0) padding = 0;
            int cur_len = strlen(combined);
            memset(combined + cur_len, ' ', padding);
            combined[cur_len + padding] = '\0';
        } else {
            memset(combined, ' ', align_col);
            combined[align_col] = '\0';
        }
        
        if (i < right_len) {
            strcat(combined, right[i]);
        }
        
        int vis_w = 0;
        int truncate_idx = 0;
        while (combined[truncate_idx] != '\0') {
            unsigned char c1 = combined[truncate_idx];
            unsigned char c2 = combined[truncate_idx + 1];
            unsigned char c3 = combined[truncate_idx + 2];
            int char_len = 1;
            if (c1 == 0xe2 && c2 == 0x94 && c3 == 0x94) {
                char_len = 3;
            }
            if (vis_w + 1 > cols) {
                break;
            }
            vis_w += 1;
            truncate_idx += char_len;
        }
        combined[truncate_idx] = '\0';
        
        fd_printf(STO, "%s\r\n", combined);
    }
    fd_printf(STO, "\r\n");
#else /* defined NO_HELP */
    fd_printf(STO, "*** Help is disabled.\r\n");
#endif /* of NO_HELP */
}

/**********************************************************************/

#define RUNCMD_ARGS_MAX 32
#define RUNCMD_EXEC_FAIL 126

static void
establish_child_signal_handlers (void)
{
    struct sigaction dfl_action;

    /* Set up the structure to specify the default action. */
    dfl_action.sa_handler = SIG_DFL;
    sigemptyset (&dfl_action.sa_mask);
    dfl_action.sa_flags = 0;

    sigaction (SIGINT, &dfl_action, NULL);
    sigaction (SIGTERM, &dfl_action, NULL);
}

static int
run_cmd(int fd, const char *cmd, const char *args_extra)
{
    pid_t pid;
    sigset_t sigm, sigm_old;
    struct sigaction ign_action, old_action;

    /* Picocom ignores SIGINT while the command is running */
    ign_action.sa_handler = SIG_IGN;
    sigemptyset (&ign_action.sa_mask);
    ign_action.sa_flags = 0;
    sigaction (SIGINT, &ign_action, &old_action);
    /* block signals, let child establish its own handlers */
    sigemptyset(&sigm);
    sigaddset(&sigm, SIGTERM);
    sigaddset(&sigm, SIGINT);
    sigprocmask(SIG_BLOCK, &sigm, &sigm_old);

    pid = fork();
    if ( pid < 0 ) {
        sigprocmask(SIG_SETMASK, &sigm_old, NULL);
        fd_printf(STO, "*** cannot fork: %s ***\r\n", strerror(errno));
        return -1;
    } else if ( pid ) {
        /* father: picocom */
        int status, r;

        /* reset the mask */
        sigprocmask(SIG_SETMASK, &sigm_old, NULL);
        /* wait for child to finish */
        do {
            r = waitpid(pid, &status, 0);
        } while ( r < 0 && errno == EINTR );
        /* reset terminal (back to raw mode) */
        term_apply(STI, 0);
        /* re-enable SIGINT */
        sigaction(SIGINT, &old_action, NULL);
        /* check and report child return status */
        if ( WIFEXITED(status) ) {
            fd_printf(STO, "\r\n*** exit status: %d ***\r\n",
                      WEXITSTATUS(status));
            return WEXITSTATUS(status);
        } else if ( WIFSIGNALED(status) ) {
            fd_printf(STO, "\r\n*** killed by signal: %d ***\r\n",
                      WTERMSIG(status));
            return -1;
        } else {
            fd_printf(STO, "\r\n*** abnormal termination: 0x%x ***\r\n", r);
            return -1;
        }
    } else {
        /* child: external program */
        long fl;
        int argc;
        char *argv[RUNCMD_ARGS_MAX + 1];
        int r;

        /* unmanage terminal, and reset it to canonical mode */
        term_drain(STI);
        term_remove(STI);
        /* flush serial port queues */
        term_flush(fd);
        /* unmanage serial port fd, without reset */
        term_erase(fd);
        /* set serial port fd to blocking mode */
        fl = fcntl(fd, F_GETFL);
        fl &= ~O_NONBLOCK;
        fcntl(fd, F_SETFL, fl);
        /* connect stdin and stdout to serial port */
        close(STI);
        close(STO);
        dup2(fd, STI);
        dup2(fd, STO);

        /* build command arguments vector */
        argc = 0;
        r = split_quoted(cmd, &argc, argv, RUNCMD_ARGS_MAX);
        if ( r < 0 ) {
            fd_printf(STE, "Cannot parse command\r\n");
            exit(RUNCMD_EXEC_FAIL);
        }
        r = split_quoted(args_extra, &argc, argv, RUNCMD_ARGS_MAX);
        if ( r < 0 ) {
            fd_printf(STE, "Cannot parse extra args\r\n");
            exit(RUNCMD_EXEC_FAIL);
        }
        if ( argc < 1 ) {
            fd_printf(STE, "No command given\r\n");
            exit(RUNCMD_EXEC_FAIL);
        }
        argv[argc] = NULL;

        /* run external command */
        fd_printf(STE, "$ %s %s\r\n", cmd, args_extra);
        establish_child_signal_handlers();
        sigprocmask(SIG_SETMASK, &sigm_old, NULL);
        execvp(argv[0], argv);

        fd_printf(STE, "exec: %s\r\n", strerror(errno));
        exit(RUNCMD_EXEC_FAIL);
    }
}

/**********************************************************************/

static int
tty_q_push(const char *s, int len) {
    int i, sz, n;
    unsigned char *b;

    for (i = 0; i < len; i++) {
        while (tty_q.len + M_MAXMAP > tty_q.sz) {
            sz = tty_q.sz * 2;
            if ( TTY_Q_SZ && sz > TTY_Q_SZ )
                return i;
            b = realloc(tty_q.buff, sz);
            if ( ! b )
                return i;
            tty_q.buff = b;
            tty_q.sz = sz;
#if 0
            fd_printf(STO, "New tty_q size: %d\r\n", sz);
#endif
        }
        if (rfc_mode) {
            tty_q.buff[tty_q.len] = (unsigned char)s[i];
            n = 1;
        } else {
            n = do_map((char *)tty_q.buff + tty_q.len,
                       opts.omap, s[i]);
        }
        tty_q.len += n;
        /* write to STO if local-echo is enabled */
        if ( opts.lecho )
            map_and_write(STO, opts.emap, s[i]);
    }

    return i;
}

/* Process command key. Returns non-zero if command results in picocom
   exit, zero otherwise. */
static int
do_command (unsigned char c)
{
    int newbaud, newbits, newstopbits;
    enum flowcntrl_e newflow;
    enum parity_e newparity;
    const char *xfr_cmd;
    char *fname;
    unsigned char hexbuf[HEXBUF_SZ];
    int n;

    switch (c) {
    case KEY_EXIT:
        return 1;
    case KEY_QUIT:
        opts.noreset = 1;
        return 1;
    case KEY_STATUS:
        show_status(0);
        break;
    case KEY_HELP:
    case KEY_KEYS:
        show_keys();
        break;
    case KEY_SEP:
        {
            time_t now;
            struct tm *tm_now;
            time(&now);
            tm_now = localtime(&now);
            fd_printf(STO, "\r\n*** %04d-%02d-%02d %02d:%02d:%02d *************************************\r\n",
                    tm_now->tm_year+1900, tm_now->tm_mon+1, tm_now->tm_mday, tm_now->tm_hour, tm_now->tm_min, tm_now->tm_sec);
        }
        break;
    case KEY_PULSE:
        fd_printf(STO, "\r\n*** pulse DTR ***\r\n");
        if ( term_pulse_dtr(tty_fd) < 0 )
            fd_printf(STO, "*** FAILED\r\n");
        else
            dtr_up = 1;
        break;
    case KEY_TOG_DTR:
        toggle_dtr();
        fd_printf(STO, "\r\n*** DTR: %s ***\r\n", DTR_STR);
        break;
    case KEY_TOG_RTS:
        toggle_rts();
        fd_printf(STO, "\r\n*** RTS: %s ***\r\n", RTS_STR);
        break;
    case KEY_BAUD:
    case KEY_BAUD_UP:
    case KEY_BAUD_DN:
        if ( c== KEY_BAUD) {
            newbaud = read_baud();
            if ( newbaud < 0 ) {
                fd_printf(STO, "*** cannot read baudrate ***\r\n");
                break;
            }
            opts.baud = newbaud;
        } else if (c == KEY_BAUD_UP) {
            opts.baud = baud_up(opts.baud);
        } else {
            opts.baud = baud_down(opts.baud);
        }
        if (rfc_mode) { rfc2217_set_baudrate(tty_fd, opts.baud); newbaud = rfc2217_get_baudrate(tty_fd); }
        else { term_set_baudrate(tty_fd, opts.baud); tty_q.len = 0; term_flush(tty_fd); term_apply(tty_fd, 1); newbaud = term_get_baudrate(tty_fd, NULL); }
        if ( opts.baud != newbaud ) {
            fd_printf(STO, "\r\n*** baud: %d (%d) ***\r\n",
                      opts.baud, newbaud);
        } else {
            fd_printf(STO, "\r\n*** baud: %d ***\r\n", opts.baud);
        }
        set_tty_write_sz(newbaud);
        break;
    case KEY_FLOW:
        opts.flow = flow_next(opts.flow);
        if (rfc_mode) { rfc2217_set_flow(tty_fd, opts.flow); newflow = rfc2217_get_flow(tty_fd); }
        else { term_set_flowcntrl(tty_fd, opts.flow); tty_q.len = 0; term_flush(tty_fd); term_apply(tty_fd, 1); newflow = term_get_flowcntrl(tty_fd); }
        if ( opts.flow != newflow ) {
            fd_printf(STO, "\r\n*** flow: %s (%s) ***\r\n",
                      flow_str[opts.flow], flow_str[newflow]);
        } else {
            fd_printf(STO, "\r\n*** flow: %s ***\r\n",
                      flow_str[opts.flow]);
        }
        break;
    case KEY_PARITY:
        opts.parity = parity_next(opts.parity);
        if (rfc_mode) { rfc2217_set_parity(tty_fd, opts.parity); newparity = rfc2217_get_parity(tty_fd); }
        else { term_set_parity(tty_fd, opts.parity); tty_q.len = 0; term_flush(tty_fd); term_apply(tty_fd, 1); newparity = term_get_parity(tty_fd); }
        if (opts.parity != newparity ) {
            fd_printf(STO, "\r\n*** parity: %s (%s) ***\r\n",
                      parity_str[opts.parity],
                      parity_str[newparity]);
        } else {
            fd_printf(STO, "\r\n*** parity: %s ***\r\n",
                      parity_str[opts.parity]);
        }
        break;
    case KEY_BITS:
        opts.databits = bits_next(opts.databits);
        if (rfc_mode) { rfc2217_set_databits(tty_fd, opts.databits); newbits = rfc2217_get_databits(tty_fd); }
        else { term_set_databits(tty_fd, opts.databits); tty_q.len = 0; term_flush(tty_fd); term_apply(tty_fd, 1); newbits = term_get_databits(tty_fd); }
        if (opts.databits != newbits ) {
            fd_printf(STO, "\r\n*** databits: %d (%d) ***\r\n",
                      opts.databits, newbits);
        } else {
            fd_printf(STO, "\r\n*** databits: %d ***\r\n",
                      opts.databits);
        }
        break;
    case KEY_STOP:
        opts.stopbits = stopbits_next(opts.stopbits);
        if (rfc_mode) { rfc2217_set_stopbits(tty_fd, opts.stopbits); newstopbits = rfc2217_get_stopbits(tty_fd); }
        else { term_set_stopbits(tty_fd, opts.stopbits); tty_q.len = 0; term_flush(tty_fd); term_apply(tty_fd, 1); newstopbits = term_get_stopbits(tty_fd); }
        if (opts.stopbits != newstopbits ) {
            fd_printf(STO, "\r\n*** stopbits: %d (%d) ***\r\n",
                      opts.stopbits, newstopbits);
        } else {
            fd_printf(STO, "\r\n*** stopbits: %d ***\r\n",
                      opts.stopbits);
        }
        break;
    case KEY_LECHO:
        opts.lecho = ! opts.lecho;
        fd_printf(STO, "\r\n*** local echo: %s ***\r\n",
                  opts.lecho ? "yes" : "no");
        break;
    case KEY_SEND:
    case KEY_RECEIVE:
        xfr_cmd = (c == KEY_SEND) ? opts.send_cmd : opts.receive_cmd;
        if ( xfr_cmd[0] == '\0' ) {
            fd_printf(STO, "\r\n*** command disabled ***\r\n");
            break;
        }
        fname = read_filename();
        if (fname == NULL) {
            fd_printf(STO, "*** cannot read filename ***\r\n");
            break;
        }
        run_cmd(tty_fd, xfr_cmd, fname);
        free(fname);
        break;
    case KEY_HEX:
        n = read_hex(hexbuf, sizeof(hexbuf));
        if ( n < 0 ) {
            fd_printf(STO, "*** cannot read hex ***\r\n");
            break;
        }
        if ( tty_q_push((char *)hexbuf, n) != n )
            fd_printf(STO, "*** output buffer full ***\r\n");
        fd_printf(STO, "*** wrote %d bytes ***\r\n", n);
        break;
    case KEY_WRITE:
        n = read_str((char *)hexbuf, sizeof(hexbuf));
        if ( n < 0 ) {
            fd_printf(STO, "*** cannot read string ***\r\n");
            break;
        }
        if ( tty_q_push((char *)hexbuf, n) != n )
            fd_printf(STO, "*** output buffer full ***\r\n");
        fd_printf(STO, "*** wrote %d bytes ***\r\n", n);
        break;
    case KEY_BREAK:
        if (rfc_mode) rfc2217_break(tty_fd); else term_break(tty_fd);
        fd_printf(STO, "\r\n*** break sent ***\r\n");
        break;
    case KEY_TIMESTAMP:
        ++tty_timestamp_mode;
        if (tty_timestamp_mode >= TTY_TIMESTAMP_MODE_NUM)
            tty_timestamp_mode = 0;
        gettimeofday(&tty_timestamp_relative_tv_ref, NULL);
        fd_printf(STO, "\r\n*** Timestamp %s ***\r\n", tty_timestamp_mode==TTY_TIMESTAMP_MODE_DISABLE ? "disabled" :
                                                       tty_timestamp_mode==TTY_TIMESTAMP_MODE_ABSOLUTE ? "absolute" : "relative");
        break;
    case KEY_DUMP:
        tty_hexdump_mode = !tty_hexdump_mode;
        tty_hexdump_offset = 0;
        fd_printf(STO, "\r\n*** Received data hexdump: %s ***\r\n",
                  tty_hexdump_mode ? "enabled" : "disabled");
        break;
    case KEY_CMD:
        read_exec_cmd();
        break;
    default:
        break;
    }

    return 0;
}

/**********************************************************************/

static struct timeval *
msec2tv (struct timeval *tv, long ms)
{
    tv->tv_sec = ms / 1000;
    tv->tv_usec = (ms % 1000) * 1000;

    return tv;
}

/* loop-exit reason */
enum le_reason {
    LE_CMD,
    LE_IDLE,
    LE_STDIN,
    LE_SIGNAL,
    LE_RECONNECT
};

static enum le_reason
loop(void)
{
    enum {
        ST_COMMAND,
        ST_TRANSPARENT
    } state;
    fd_set rdset, wrset;
    int r, n;
    int stdin_closed;

    state = ST_TRANSPARENT;
    if ( ! opts.exit )
        stdin_closed = 0;
    else
        stdin_closed = 1;

    while ( ! sig_exit ) {
        struct timeval tv, *ptv;

        ptv = NULL;
        FD_ZERO(&rdset);
        FD_ZERO(&wrset);
        if ( ! stdin_closed ) FD_SET(STI, &rdset);
        if ( ! opts.exit ) FD_SET(tty_fd, &rdset);
        if ( tty_q.len ) {
            FD_SET(tty_fd, &wrset);
        } else {
            if ( opts.exit_after >= 0 ) {
                msec2tv(&tv, opts.exit_after);
                ptv = &tv;
            } else if ( stdin_closed ) {
                /* stdin closed, output queue empty, and no
                   idle timeout: Exit. */
                return LE_STDIN;
            }
        }

        r = select(tty_fd + 1, &rdset, &wrset, NULL, ptv);
        if ( r < 0 )  {
            if ( errno == EINTR )
                continue;
            else
                fatal("select failed: %d : %s", errno, strerror(errno));
        }
        if ( r == 0 ) {
            /* Idle timeout expired */
            return LE_IDLE;
        }

        if ( FD_ISSET(STI, &rdset) ) {
            /* read from terminal */
            char buff_rd[STI_RD_SZ];
            int i;
            unsigned char c;

            do {
                n = read(STI, buff_rd, sizeof(buff_rd));
            } while (n < 0 && errno == EINTR);
            if (n == 0) {
                stdin_closed = 1;
                pinfo("\r\n** read zero bytes from stdin **\r\n");
                goto skip_proc_STI;
            } else if (n < 0) {
                /* is this really necessary? better safe than sorry! */
                if ( errno != EAGAIN && errno != EWOULDBLOCK )
                    fatal("read from stdin failed: %s", strerror(errno));
                else
                    goto skip_proc_STI;
            }

            for ( i = 0; i < n; i++ ) {
                c = buff_rd[i];
                switch (state) {
                case ST_COMMAND:
                    if ( c == opts.escape ) {
                        /* pass the escape character down */
                        if ( tty_q_push((char *)&c, 1) != 1 )
                            fd_printf(STO, "\x07");
                    } else {
                        /* process command key */
                        if ( do_command(c) )
                            /* picocom exit */
                            return LE_CMD;
                    }
                    state = ST_TRANSPARENT;
                    break;
                case ST_TRANSPARENT:
                    if ( ! opts.noescape && c == opts.escape )
                        state = ST_COMMAND;
                    else
                        if ( tty_q_push((char *)&c, 1) != 1 )
                            fd_printf(STO, "\x07");
                    break;
                default:
                    assert(0);
                    break;
                }
            }
        }
    skip_proc_STI:

        if ( FD_ISSET(tty_fd, &rdset) ) {

            char buff_rd[TTY_RD_SZ];
            char buff_map[TTY_RD_SZ * M_MAXMAP];

            /* read from port */

            do {
                n = port_read(tty_fd, &buff_rd, sizeof(buff_rd));
            } while (n < 0 && errno == EINTR);
            if (n == 0) {
                if ( ! opts.no_reconnect ) {
                    return LE_RECONNECT;
                } else {
                    fatal("read from port failed: Device disconnected");
                }
            } else if ( n < 0 ) {
                if ( errno != EAGAIN && errno != EWOULDBLOCK ) {
                    if ( ! opts.no_reconnect ) {
                        return LE_RECONNECT;
                    } else {
                        fatal("read from port failed: %s", strerror(errno));
                    }
                }
            } else {
                int i;
                char *bmp = &buff_map[0];
                if ( opts.log_filename )
                    if ( writen_ni(log_fd, buff_rd, n) < n )
                        fatal("write to logfile failed: %s", strerror(errno));
                if (tty_hexdump_mode) {
                    for (i = 0; i < n; i += 16) {
                        char dump[80];
                        int count = n - i;
                        int dump_len;
                        if (count > 16) count = 16;
                        dump_len = hexdump_format_line(dump, sizeof(dump),
                                                       tty_hexdump_offset,
                                                       (unsigned char *)buff_rd + i,
                                                       count);
                        if (dump_len < 0 || writen_ni(STO, dump, dump_len) < dump_len)
                            fatal("write to stdout failed: %s", strerror(errno));
                        tty_hexdump_offset += count;
                    }
                } else {
                    for (i = 0; i < n; i++) {
                        bmp += do_timestamp(bmp, buff_rd[i]);
                        bmp += do_map(bmp, opts.imap, buff_rd[i]);
                    }
                    n = bmp - buff_map;
                    if ( writen_ni(STO, buff_map, n) < n )
                        fatal("write to stdout failed: %s", strerror(errno));
                }
            }
        }

        if ( FD_ISSET(tty_fd, &wrset) ) {

            /* write to port */

            int sz;
            sz = (tty_q.len < tty_write_sz) ? tty_q.len : tty_write_sz;
            do {
                if (opts.txdelay.tv_nsec) {
                    n = port_write(tty_fd, tty_q.buff, 1);
                    nanosleep(&opts.txdelay, NULL);
                } else {
                    n = port_write(tty_fd, tty_q.buff, sz);
                }
            } while ( n < 0 && errno == EINTR );
            if ( n <= 0 ) {
                if ( n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ) {
                    /* No-op */
                } else {
                    if ( ! opts.no_reconnect ) {
                        return LE_RECONNECT;
                    } else {
                        fatal("write to port failed: %s", strerror(errno));
                    }
                }
            }
            if ( opts.lecho && opts.log_filename )
                if ( writen_ni(log_fd, tty_q.buff, n) < n )
                    fatal("write to logfile failed: %s", strerror(errno));
            memmove(tty_q.buff, tty_q.buff + n, tty_q.len - n);
            tty_q.len -= n;
        }
    }
    return LE_SIGNAL;
}

/**********************************************************************/

static void
deadly_handler(int signum)
{
    (void)signum; /* silence unused warning */

    if ( ! sig_exit ) {
        sig_exit = 1;
        kill(0, SIGTERM);
    }
}

static void
establish_signal_handlers (void)
{
        struct sigaction exit_action, ign_action;

        /* Set up the structure to specify the exit action. */
        exit_action.sa_handler = deadly_handler;
        sigemptyset (&exit_action.sa_mask);
        exit_action.sa_flags = 0;

        /* Set up the structure to specify the ignore action. */
        ign_action.sa_handler = SIG_IGN;
        sigemptyset (&ign_action.sa_mask);
        ign_action.sa_flags = 0;

        sigaction (SIGTERM, &exit_action, NULL);
        sigaction (SIGINT, &exit_action, NULL);

        sigaction (SIGHUP, &ign_action, NULL);
        sigaction (SIGQUIT, &ign_action, NULL);
        sigaction (SIGALRM, &ign_action, NULL);
        sigaction (SIGUSR1, &ign_action, NULL);
        sigaction (SIGUSR2, &ign_action, NULL);
        sigaction (SIGPIPE, &ign_action, NULL);
}

/**********************************************************************/

static void
show_usage(char *name)
{
#ifndef NO_HELP
    char *s;

    s = strrchr(name, '/');
    s = s ? s+1 : name;

    printf("picocom v%s\n", VERSION_STR);

    printf("\nCompiled-in options:\n");
    printf("  TTY_Q_SZ is %d\n", TTY_Q_SZ);
#ifdef HIGH_BAUD
    printf("  HIGH_BAUD is enabled\n");
#endif
#ifdef USE_FLOCK
    printf("  USE_FLOCK is enabled\n");
#endif
#ifdef UUCP_LOCK_DIR
    printf("  UUCP_LOCK_DIR is: %s\n", UUCP_LOCK_DIR);
#endif
#ifdef LINENOISE
    printf("  LINENOISE is enabled\n");
    printf("  HISTFILE is: %s\n", HISTFILE);
#endif
#ifdef USE_CUSTOM_BAUD
    printf("  USE_CUSTOM_BAUD is enabled\n");
    if ( ! use_custom_baud() )
        printf("  NO_CUSTOM_BAUD is set\n");
#endif

    char imap_buf[128],omap_buf[128],emap_buf[128];
    format_map(imap_buf, 128, opts.imap);
    format_map(omap_buf, 128, opts.omap);
    format_map(emap_buf, 128, opts.emap);

    printf("\nUsage is: %s [options] <device>\n", s);
    printf("  device: /dev/ttyUSB0 or rfc2217://IP:PORT\n");
    printf("Options are:\n");
    printf("  --<b>aud <baudrate>\n");
    printf("  --<f>low x (=soft,xon/xoff) | h (=hard) | n (=none)\n");
    printf("  --parit<y> o (=odd) | e (=even) | n (=none)\n");
    printf("  --<d>atabits 5 | 6 | 7 | 8\n");
    printf("  --sto<p>bits 1 | 2\n");
    printf("  --<T>xdelay <nsec>\n");
    printf("  --<e>scape <char>\n");
    printf("  --<n>o-escape\n");
    printf("  --e<c>ho\n");
    printf("  --no<i>nit\n");
    printf("  --no<r>eset\n");
    printf("  --hang<u>p\n");
    printf("  --no<l>ock\n");
    printf("  --<s>end-cmd <command>\n");
    printf("  --recei<v>e-cmd <command>\n");
    printf("  --imap <map> [%s] (read from serial port, if care 'cr(\\r)', remove 'igncr,lfcrlf')\n", imap_buf);
    printf("  --omap <map> [%s] (sent to serial port)\n", omap_buf);
    printf("  --emap <map> [%s] (echoed to terminal when enabled '--echo')\n", emap_buf);
    printf("  --lo<g>file <filename>\n");
    printf("  --init<S>tring <string>\n");
    printf("  --e<x>it-after <msec>\n");
    printf("  --e<X>it\n");
    printf("  --lower-rts\n");
    printf("  --raise-rts\n");
    printf("  --lower-dtr\n");
    printf("  --raise-dtr\n");
    printf("  --<t>imestamp\n");
#ifdef INOTIFY_SUPPORT
    printf("  --<a>uto-connect new | latest | direct (default: direct)\n");
    printf("  --no-reconnect\n");
#endif
    printf("  --color 0..255|bold|none|list (default: bold)\n");
    printf("  --<q>uiet\n");
    printf("  --version\n");
    printf("  --<h>elp\n");
    printf("<map> is a comma-separated list of one or more of:\n");
    printf("  crlf : map CR --> LF\n");
    printf("  crcrlf : map CR --> CR + LF\n");
    printf("  igncr : ignore CR\n");
    printf("  lfcr : map LF --> CR\n");
    printf("  lfcrlf : map LF --> CR + LF\n");
    printf("  ignlf : ignore LF\n");
    printf("  bsdel : map BS --> DEL\n");
    printf("  delbs : map DEL --> BS\n");
    printf("  spchex : map special chars (excl. CR, LF & TAB) --> hex\n");
    printf("  tabhex : map TAB --> hex\n");
    printf("  crhex : map CR --> hex\n");
    printf("  lfhex : map LF --> hex\n");
    printf("  8bithex : map 8-bit chars --> hex\n");
    printf("  nrmhex : map normal ASCII chars --> hex\n");
    printf("<?> indicates the equivalent short option.\n");
    printf("Short options are prefixed by \"-\" instead of by \"--\".\n");

    printf("\nConfiguration File:\n");
    printf("  Location: ~/.config/picocom/config (or $XDG_CONFIG_HOME/picocom/config)\n");
    printf("  Format:\n");
    printf("    [default]\n");
    printf("    baudrate = 115200\n");
    printf("    flow = hard | soft | none             (default: none)\n");
    printf("    parity = even | odd | none            (default: none)\n");
    printf("    databits = 5 | 6 | 7 | 8              (default: 8)\n");
    printf("    stopbits = 1 | 2                      (default: 1)\n");
    printf("    auto-connect = new | latest | direct  (default: direct)\n");
    printf("    no-reconnect = true | false           (default: false)\n");
    printf("    color = 0..255 | bold | none          (default: bold)\n");
    printf("\n");
    printf("    [my_profile]\n");
    printf("    device = /dev/ttyUSB0\n");
    printf("    baudrate = 115200\n");
    printf("\n");
    printf("  Usage:\n");
    printf("    Run 'picocom <profile>' to connect using configured profile settings.\n");
#else /* defined NO_HELP */
    printf("Help disabled.\n");
#endif /* of NO_HELP */
    fflush(stdout);
}

/**********************************************************************/

struct serial_device_info {
    char path[PATH_MAX];
    double creation_time;
};

static void trim_space(char *str);

/*
 * Get the device "creation" time using st_ctime.
 * On POSIX, st_ctime is the status change time. For dynamic device nodes
 * in /dev/, this closely approximates the node's creation/insertion time.
 */
static double
get_device_creation_time(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0) {
        return (double)st.st_ctime;
    }
    return -1.0;
}

static int
scan_serial_devices(struct serial_device_info *devices, int max_devices)
{
    DIR *dir;
    struct dirent *entry;
    int count = 0;
    if (max_devices <= 0) return 0;
    const char *sys_class_tty = getenv("PICOCOM_SYS_CLASS_TTY");
    int is_mock = (sys_class_tty != NULL);
    if (!sys_class_tty) {
        sys_class_tty = "/sys/class/tty";
    }

    dir = opendir(sys_class_tty);
    if (!dir) return 0;

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;

        char sys_dev_path[1024];
        snprintf(sys_dev_path, sizeof(sys_dev_path), "%s/%s/device", sys_class_tty, entry->d_name);
        
        int is_valid = 0;
        if (is_mock) {
            is_valid = 1;
        } else {
            if (access(sys_dev_path, F_OK) == 0) {
                is_valid = 1;
            }
        }

        if (!is_valid) continue;

        char dev_path[PATH_MAX];
        snprintf(dev_path, sizeof(dev_path), "/dev/%s", entry->d_name);

        if (is_mock) {
            char entry_file[1024];
            snprintf(entry_file, sizeof(entry_file), "%s/%s", sys_class_tty, entry->d_name);
            FILE *ef = fopen(entry_file, "r");
            if (ef) {
                char content[PATH_MAX];
                if (fgets(content, sizeof(content), ef)) {
                    trim_space(content);
                    if (content[0] == '/') {
                        strncpy(dev_path, content, sizeof(dev_path));
                        dev_path[sizeof(dev_path) - 1] = '\0';
                    }
                }
                fclose(ef);
            }
        }

        double ctime = get_device_creation_time(dev_path);
        if (ctime >= 0) {
            strncpy(devices[count].path, dev_path, sizeof(devices[count].path));
            devices[count].path[sizeof(devices[count].path) - 1] = '\0';
            devices[count].creation_time = ctime;
            count++;
            if (count >= max_devices) break;
        }
    }
    closedir(dir);
    return count;
}

static char *
resolve_auto_connect_port(double start_time)
{
    struct serial_device_info devices[128];
    int count;
    int i;

    if (opts.auto_connect == AUTO_CONNECT_LATEST) {
        count = scan_serial_devices(devices, 128);
        if (count > 0) {
            int latest_idx = 0;
            for (i = 1; i < count; i++) {
                if (devices[i].creation_time > devices[latest_idx].creation_time) {
                    latest_idx = i;
                }
            }
            return strdup(devices[latest_idx].path);
        }
        
        if (!opts.no_reconnect) {
            pinfo("Waiting for latest tty device to appear...\r\n");
            while (1) {
                count = scan_serial_devices(devices, 128);
                if (count > 0) {
                    int latest_idx = 0;
                    for (i = 1; i < count; i++) {
                        if (devices[i].creation_time > devices[latest_idx].creation_time) {
                            latest_idx = i;
                        }
                    }
                    return strdup(devices[latest_idx].path);
                }
                for (int s = 0; s < 50; s++) {
                    if (check_exit_keys() || sig_exit) {
                        sig_exit = 1;
                        return NULL;
                    }
                    usleep(10000);
                }
            }
        }
    } else if (opts.auto_connect == AUTO_CONNECT_NEW) {
        pinfo("Waiting for new tty device to appear...\r\n");
        while (1) {
            count = scan_serial_devices(devices, 128);
            int latest_idx = -1;
            for (i = 0; i < count; i++) {
                if (devices[i].creation_time > start_time) {
                    if (latest_idx == -1 || devices[i].creation_time > devices[latest_idx].creation_time) {
                        latest_idx = i;
                    }
                }
            }
            if (latest_idx != -1) {
                return strdup(devices[latest_idx].path);
            }
            for (int s = 0; s < 50; s++) {
                if (check_exit_keys() || sig_exit) {
                    sig_exit = 1;
                    return NULL;
                }
                usleep(10000);
            }
        }
    }

    return NULL;
}

/**********************************************************************/

static char *
get_config_path(void)
{
    static char path[1024];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    int r;

    if (xdg && xdg[0] == '/') {
        r = snprintf(path, sizeof(path), "%s/picocom/config", xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || home[0] != '/') return NULL;
        r = snprintf(path, sizeof(path), "%s/.config/picocom/config", home);
    }

    if (r < 0 || (size_t)r >= sizeof(path)) return NULL;
    return path;
}

/**********************************************************************/

static void
trim_space(char *str)
{
    char *end;
    char *start = str;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') {
        start++;
    }
    if (start != str) {
        memmove(str, start, strlen(start) + 1);
    }
    end = str + strlen(str) - 1;
    while (end >= str && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) {
        *end = '\0';
        end--;
    }
}

static void
apply_config_item(const char *key, const char *val)
{
    if (strcasecmp(key, "device") == 0) {
        if (opts.port) free(opts.port);
        opts.port = strdup(val);
        if (!opts.port) fatal("out of memory");
    } else if (strcasecmp(key, "baudrate") == 0) {
        opts.baud = atoi(val);
    } else if (strcasecmp(key, "flow") == 0) {
        if (strcasecmp(val, "hard") == 0) opts.flow = FC_RTSCTS;
        else if (strcasecmp(val, "soft") == 0) opts.flow = FC_XONXOFF;
        else opts.flow = FC_NONE;
    } else if (strcasecmp(key, "parity") == 0) {
        if (strcasecmp(val, "even") == 0) opts.parity = P_EVEN;
        else if (strcasecmp(val, "odd") == 0) opts.parity = P_ODD;
        else opts.parity = P_NONE;
    } else if (strcasecmp(key, "databits") == 0) {
        opts.databits = atoi(val);
    } else if (strcasecmp(key, "stopbits") == 0) {
        opts.stopbits = atoi(val);
    } else if (strcasecmp(key, "auto-connect") == 0) {
        if (strcasecmp(val, "new") == 0) opts.auto_connect = AUTO_CONNECT_NEW;
        else if (strcasecmp(val, "latest") == 0) opts.auto_connect = AUTO_CONNECT_LATEST;
        else opts.auto_connect = AUTO_CONNECT_DIRECT;
    } else if (strcasecmp(key, "no-reconnect") == 0) {
        if (strcasecmp(val, "true") == 0 || strcasecmp(val, "yes") == 0 || strcmp(val, "1") == 0) {
            opts.no_reconnect = 1;
        } else {
            opts.no_reconnect = 0;
        }
    } else if (strcasecmp(key, "color") == 0) {
        int parsed = parse_color(val);
        if (parsed >= -1) {
            opts.color = parsed;
        }
    }
}

static int profile_matched = 0;
static int profile_has_device = 0;

static void
parse_config_file(const char *profile)
{
    char *cfg = get_config_path();
    if (!cfg) return;

    FILE *f;
    char line[1024];
    int in_section;

    profile_matched = 0;
    profile_has_device = 0;

    // Pass 1: Parse [default] section
    f = fopen(cfg, "r");
    if (!f) return;
    in_section = 0;
    while (fgets(line, sizeof(line), f)) {
        trim_space(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') {
            continue;
        }
        if (line[0] == '[' && line[strlen(line) - 1] == ']') {
            line[strlen(line) - 1] = '\0';
            char *sec = line + 1;
            trim_space(sec);
            if (strcmp(sec, "default") == 0) {
                in_section = 1;
                if (profile && strcmp(profile, "default") == 0) {
                    profile_matched = 1;
                }
            } else {
                in_section = 0;
            }
            continue;
        }
        if (in_section) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            char *key = line;
            char *val = eq + 1;
            trim_space(key);
            trim_space(val);
            char *sc = strchr(val, ';');
            if (sc) *sc = '\0';
            char *hc = strchr(val, '#');
            if (hc) *hc = '\0';
            trim_space(val);
            if (profile_matched && strcasecmp(key, "device") == 0) {
                profile_has_device = 1;
            }
            apply_config_item(key, val);
        }
    }
    fclose(f);

    // Pass 2: Parse [profile] section (if specified and not default)
    if (profile && strcmp(profile, "default") != 0) {
        f = fopen(cfg, "r");
        if (!f) return;
        in_section = 0;
        while (fgets(line, sizeof(line), f)) {
            trim_space(line);
            if (line[0] == '\0' || line[0] == '#' || line[0] == ';') {
                continue;
            }
            if (line[0] == '[' && line[strlen(line) - 1] == ']') {
                line[strlen(line) - 1] = '\0';
                char *sec = line + 1;
                trim_space(sec);
                if (strcmp(sec, profile) == 0) {
                    in_section = 1;
                    profile_matched = 1;
                } else {
                    in_section = 0;
                }
                continue;
            }
            if (in_section) {
                char *eq = strchr(line, '=');
                if (!eq) continue;
                *eq = '\0';
                char *key = line;
                char *val = eq + 1;
                trim_space(key);
                trim_space(val);
                char *sc = strchr(val, ';');
                if (sc) *sc = '\0';
                char *hc = strchr(val, '#');
                if (hc) *hc = '\0';
                trim_space(val);
                if (profile_matched && strcasecmp(key, "device") == 0) {
                    profile_has_device = 1;
                }
                apply_config_item(key, val);
            }
        }
        fclose(f);
    }
}

/**********************************************************************/


static void
parse_args(int argc, char *argv[])
{
    int r;
    static struct picocom_options opts_default;
    static int default_saved = 0;

    if (!default_saved) {
        if (getenv("NO_COLOR") != NULL) {
            opts.color = COLOR_NONE;
        }
        opts_default = opts;
        default_saved = 1;
    }

    static struct option longOptions[] =
    {
        {"receive-cmd", required_argument, 0, 'v'},
        {"send-cmd", required_argument, 0, 's'},
        {"imap", required_argument, 0, 'I' },
        {"omap", required_argument, 0, 'O' },
        {"emap", required_argument, 0, 'E' },
        {"escape", required_argument, 0, 'e'},
        {"no-escape", no_argument, 0, 'n'},
        {"echo", no_argument, 0, 'c'},
        {"noinit", no_argument, 0, 'i'},
        {"noreset", no_argument, 0, 'r'},
        {"hangup", no_argument, 0, 'u'},
        {"nolock", no_argument, 0, 'l'},
        {"flow", required_argument, 0, 'f'},
        {"baud", required_argument, 0, 'b'},
        {"parity", required_argument, 0, 'y'},
        {"databits", required_argument, 0, 'd'},
        {"stopbits", required_argument, 0, 'p'},
        {"logfile", required_argument, 0, 'g'},
        {"timestamp", no_argument, 0, 't'},
        {"initstring", required_argument, 0, 'S'},
        {"exit-after", required_argument, 0, 'x'},
        {"exit", no_argument, 0, 'X'},
        {"lower-rts", no_argument, 0, 1},
        {"lower-dtr", no_argument, 0, 2},
        {"raise-rts", no_argument, 0, 3},
        {"raise-dtr", no_argument, 0, 4},
#ifdef INOTIFY_SUPPORT
        {"auto-connect", required_argument, 0, 'a'},
        {"no-reconnect", no_argument, 0, 5},
#endif
        {"color", required_argument, 0, 6},
        {"tx-delay", required_argument, 0, 'T'},
        {"quiet", no_argument, 0, 'q'},
        {"version", no_argument, 0, 7},
        {"help", no_argument, 0, 'h'},
        {0, 0, 0, 0}
    };

    /* First pass getopt to find target profile name */
    optind = 1;
    opterr = 0;
    while (1) {
        int optionIndex = 0;
        int c = getopt_long(argc, argv, "htira:ulcqXnv:s:r:e:f:b:y:d:p:g:I:x:T:",
                            longOptions, &optionIndex);
        if (c < 0) break;
    }

    char *profile = NULL;
    if (optind < argc) {
        profile = argv[argc-1];
    }

    /* Restore defaults before applying configuration */
    opts = opts_default;

    if (profile && profile[0] != '\0' && profile[0] != '-') {
        parse_config_file(profile);
    } else {
        parse_config_file("");
    }

    /* Second pass getopt to apply command line overrides */
    optind = 1;
    opterr = 1;
    r = 0;
    while (1) {
        int optionIndex = 0;
        int c;
        int map;
        char *ep;

        c = getopt_long(argc, argv, "htira:ulcqXnv:s:r:e:f:b:y:d:p:g:I:x:T:",
                        longOptions, &optionIndex);

        if (c < 0)
            break;

        switch (c) {
        case 't':
            tty_timestamp_mode = TTY_TIMESTAMP_MODE_ABSOLUTE;
            break;
        case 's':
            strncpy(opts.send_cmd, optarg, sizeof(opts.send_cmd));
            opts.send_cmd[sizeof(opts.send_cmd) - 1] = '\0';
            break;
        case 'v':
            strncpy(opts.receive_cmd, optarg, sizeof(opts.receive_cmd));
            opts.receive_cmd[sizeof(opts.receive_cmd) - 1] = '\0';
            break;
        case 'I':
            map = parse_map(optarg);
            if (map >= 0) opts.imap = map;
            else { fprintf(stderr, "Invalid --imap\n"); r = -1; }
            break;
        case 'O':
            map = parse_map(optarg);
            if (map >= 0) opts.omap = map;
            else { fprintf(stderr, "Invalid --omap\n"); r = -1; }
            break;
        case 'E':
            map = parse_map(optarg);
            if (map >= 0) opts.emap = map;
            else { fprintf(stderr, "Invalid --emap\n"); r = -1; }
            break;
        case 'c':
            opts.lecho = 1;
            break;
        case 'i':
            opts.noinit = 1;
            break;
        case 'r':
            opts.noreset = 1;
            break;
        case 'u':
            opts.hangup = 1;
            break;
        case 'l':
#if defined (UUCP_LOCK_DIR) || defined (USE_FLOCK)
            opts.nolock = 1;
#endif
            break;
        case 'e':
            opts.escape = CKEY(optarg[0]);
            break;
        case 'n':
            opts.noescape = 1;
            break;
        case 'f':
            switch (optarg[0]) {
            case 'X':
            case 'x':
            case 'S':
            case 's':
                opts.flow = FC_XONXOFF;
                break;
            case 'H':
            case 'h':
                opts.flow = FC_RTSCTS;
                break;
            case 'N':
            case 'n':
                opts.flow = FC_NONE;
                break;
            default:
                fprintf(stderr, "Invalid --flow: %c\n", optarg[0]);
                r = -1;
                break;
            }
            break;
        case 'b':
            opts.baud = atoi(optarg);
            if ( opts.baud == 0 || ! term_baud_ok(opts.baud) ) {
                fprintf(stderr, "Invalid --baud: %d\n", opts.baud);
                r = -1;
            }
            break;
        case 'y':
            switch (optarg[0]) {
            case 'e':
                opts.parity = P_EVEN;
                break;
            case 'o':
                opts.parity = P_ODD;
                break;
            case 'n':
                opts.parity = P_NONE;
                break;
            default:
                fprintf(stderr, "Invalid --parity: %c\n", optarg[0]);
                r = -1;
                break;
            }
            break;
        case 'd':
            switch (optarg[0]) {
            case '5':
                opts.databits = 5;
                break;
            case '6':
                opts.databits = 6;
                break;
            case '7':
                opts.databits = 7;
                break;
            case '8':
                opts.databits = 8;
                break;
            default:
                fprintf(stderr, "Invalid --databits: %c\n", optarg[0]);
                r = -1;
                break;
            }
            break;
        case 'p':
            opts.stopbits = 1;
            switch (optarg[0]) {
            case '1':
                break;
            case '2':
                opts.stopbits = 2;
                break;
            /* For backwards compatibility, you can use 'p' to set
               the parity as well */
            case 'e':
                opts.parity = P_EVEN;
                break;
            case 'o':
                opts.parity = P_ODD;
                break;
            case 'n':
                opts.parity = P_NONE;
                break;
            default:
                fprintf(stderr, "Invalid --stopbits: %c\n", optarg[0]);
                r = -1;
                break;
            }
            break;
        case 'g':
            if ( opts.log_filename ) free(opts.log_filename);
            opts.log_filename = strdup(optarg);
            break;
        case 'S':
            if ( opts.initstring ) free(opts.initstring);
            opts.initstring = strdup(optarg);
            break;
        case 1:
            opts.lower_rts = 1;
            break;
        case 2:
            opts.lower_dtr = 1;
            break;
        case 3:
            opts.raise_rts = 1;
            break;
        case 4:
            opts.raise_dtr = 1;
            break;
        case 'T':
            opts.txdelay.tv_nsec = strtol(optarg, &ep, 10);

            /* Limit to 1 second */
            if (!ep || *ep != '\0' || opts.txdelay.tv_nsec < 0 || opts.txdelay.tv_nsec >= 1000000000) {
                fprintf(stderr, "Invalid --tx-delay (must be between 0 and 999999999): %s\n", optarg);
                r = -1;
            }
            break;
        case 'x':
            opts.exit_after = strtol(optarg, &ep, 10);
            if ( ! ep || *ep != '\0' || opts.exit_after < 0 ) {
                fprintf(stderr, "Invalid --exit-after: %s\n", optarg);
                r = -1;
                break;
            }
            break;
        case 'X':
            opts.exit = 1;
            break;
#ifdef INOTIFY_SUPPORT
        case 'a':
            if (strcasecmp(optarg, "new") == 0) {
                opts.auto_connect = AUTO_CONNECT_NEW;
            } else if (strcasecmp(optarg, "latest") == 0) {
                opts.auto_connect = AUTO_CONNECT_LATEST;
            } else if (strcasecmp(optarg, "direct") == 0) {
                opts.auto_connect = AUTO_CONNECT_DIRECT;
            } else {
                fprintf(stderr, "Invalid --auto-connect strategy: %s\n", optarg);
                r = -1;
            }
            break;
        case 5:
            opts.no_reconnect = 1;
            break;
#endif
        case 6: {
            int parsed = parse_color(optarg);
            if (parsed == -2) {
                print_color_list();
                exit(EXIT_SUCCESS);
            } else if (parsed >= -1) {
                opts.color = parsed;
            } else {
                fprintf(stderr, "Invalid --color: %s (must be none, bold, list, or 0..255)\n", optarg);
                r = -1;
            }
            break;
        }
        case 7:
            printf("picocom version %s\n", VERSION_STR);
            exit(EXIT_SUCCESS);
        case 'q':
            opts.quiet = 1;
            break;
        case 'h':
            show_usage(argv[0]);
            exit(EXIT_SUCCESS);
        case '?':
        default:
            fprintf(stderr, "Unrecognized option(s)\n");
            r = -1;
            break;
        }
        if ( r < 0 ) {
            fprintf(stderr, "Run with '--help'.\n");
            exit(EXIT_FAILURE);
        }
    } /* while */

    if ( opts.raise_rts && opts.lower_rts ) {
        fprintf(stderr, "Both --raise-rts and --lower-rts given\n");
        exit(EXIT_FAILURE);
    }
    if ( opts.raise_dtr && opts.lower_dtr ) {
        fprintf(stderr, "Both --raise-dtr and --lower-dtr given\n");
        exit(EXIT_FAILURE);
    }

    /* --exit overrides --exit-after */
    if ( opts.exit ) opts.exit_after = -1;

    if ( (argc - optind) < 1 ) {
        if ( ! opts.port && opts.auto_connect == AUTO_CONNECT_DIRECT ) {
            fprintf(stderr, "No port given\n");
            fprintf(stderr, "Run with '--help'.\n");
            exit(EXIT_FAILURE);
        }
    } else {
        if ( ! profile_matched || ! profile_has_device ) {
            if ( opts.port ) free(opts.port);
            opts.port = strdup(argv[argc-1]);
            if ( ! opts.port ) {
                fprintf(stderr, "Out of memory\n");
                exit(EXIT_FAILURE);
            } else {
                opts.port = autocomplete_common_ports(opts.port);
            }
        }
    }

}

/**********************************************************************/

char *autocomplete_common_ports(char *port)
{
    char test[200];
    char *tmp = strdup(port);
    int i = 0;

    if (rfc2217_is_url(port))
        return port;

    /*
     * Only try autocomplete, if it does not start with a "/". This way we avoid
     * autocompletion on already complete paths
     */
    if (!strncmp(port, "/", 1)) {
        return port;
    }

    printf("Port is not an absolute path - trying autocomplete.\r\n");

    while(tmp[i]) {
        tmp[i] = toupper(tmp[i]);
        i++;
    }
    sprintf(test, "/dev/tty%s", tmp);
    printf("Using port %s.\r\n", test);
    return strdup(test);
}

static void
set_dtr_rts (void)
{
    int r;
    if (rfc_mode) {
        if (opts.lower_rts) { if (rfc2217_set_rts(tty_fd, 0) < 0) fatal("failed to lower RTS of port"); rts_up = 0; }
        else if (opts.raise_rts) { if (rfc2217_set_rts(tty_fd, 1) < 0) fatal("failed to raise RTS of port"); rts_up = 1; }
        if (opts.lower_dtr) { if (rfc2217_set_dtr(tty_fd, 0) < 0) fatal("failed to lower DTR of port"); dtr_up = 0; }
        else if (opts.raise_dtr) { if (rfc2217_set_dtr(tty_fd, 1) < 0) fatal("failed to raise DTR of port"); dtr_up = 1; }
        return;
    }
    if ( opts.lower_rts ) {
        r = term_lower_rts(tty_fd);
        if ( r < 0 )
            fatal("failed to lower RTS of port: %s",
                  term_strerror(term_errno, errno));
        rts_up = 0;
    } else if ( opts.raise_rts ) {
        r = term_raise_rts(tty_fd);
        if ( r < 0 )
            fatal("failed to raise RTS of port: %s",
                  term_strerror(term_errno, errno));
        rts_up = 1;
    }

    if ( opts.lower_dtr ) {
        r = term_lower_dtr(tty_fd);
        if ( r < 0 )
            fatal("failed to lower DTR of port: %s",
                  term_strerror(term_errno, errno));
        dtr_up = 0;
    } else if ( opts.raise_dtr ) {
        r = term_raise_dtr(tty_fd);
        if ( r < 0 )
            fatal("failed to raise DTR of port: %s",
                  term_strerror(term_errno, errno));
        dtr_up = 1;
    }
    /* Try to read the status of the modem-control lines from the
       port. */
    r = term_get_mctl(tty_fd);
    if ( r >= 0 && r != MCTL_UNAVAIL ) {
        rts_up = (r & MCTL_RTS) != 0;
        dtr_up = (r & MCTL_DTR) != 0;
    }
}

static int
wait_for_file (const char *file)
{
    int timeout = 1000;
    int first_attempt = 1;
    
    int fd = open(file, O_RDWR | O_NONBLOCK | O_NOCTTY);
    if (fd >= 0) {
        close(fd);
        return 0;
    }
    
    while (!sig_exit) {
        if (check_exit_keys()) {
            sig_exit = 1;
            return -EINTR;
        }
        
        fd = open(file, O_RDWR | O_NONBLOCK | O_NOCTTY);
        if (fd >= 0) {
            close(fd);
            if (!first_attempt) {
                fd_printf(STO, "Found %s\r\n", file);
            }
            return 0;
        } else {
            if (errno == EACCES) {
                if (first_attempt) {
                    fd_printf(STO, "Waiting for %s...\r\n", file);
                    first_attempt = 0;
                }
                /* Wait until udev has setup the permissions */
                while (1) {
                    fd = open(file, O_RDWR | O_NONBLOCK | O_NOCTTY);
                    if (fd >= 0) {
                        close(fd);
                        fd_printf(STO, "Found %s\r\n", file);
                        return 0;
                    }
                    if (errno != EACCES) {
                        break;
                    }
                    usleep(10000); // 10ms
                    if (check_exit_keys() || sig_exit) {
                        sig_exit = 1;
                        return -EINTR;
                    }
                    if (--timeout <= 0) {
                        return -EACCES;
                    }
                }
            }
        }
        
        if (first_attempt) {
            fd_printf(STO, "Waiting for %s...\r\n", file);
            first_attempt = 0;
        }
        
        for (int s = 0; s < 50; s++) {
            if (check_exit_keys() || sig_exit) {
                sig_exit = 1;
                return -EINTR;
            }
            usleep(10000);
        }
    }
    return -EINTR;
}

int
main (int argc, char *argv[])
{
    int xcode = EXIT_SUCCESS;
    int ler = LE_CMD;
    int r;

    parse_args(argc, argv);

#ifdef LINENOISE
    init_history();
#endif

reconnect_loop:

    establish_signal_handlers();

    r = term_lib_init();
    if ( r < 0 )
        fatal("term_lib_init failed: %s", term_strerror(term_errno, errno));

    /* Set STDIN to raw mode early so we can capture Ctrl-A + Ctrl-X during waits */
    if ( ! opts.exit ) {
        if ( isatty(STI) ) {
            r = term_add(STI);
            if ( r < 0 && term_errno != TERM_EEXISTS )
                fatal("failed to add I/O device: %s",
                      term_strerror(term_errno, errno));
            if ( r >= 0 ) {
                term_set_raw(STI);
                r = term_apply(STI, 0);
                if ( r < 0 )
                    fatal("failed to set I/O device to raw mode: %s",
                          term_strerror(term_errno, errno));
            }
        }
    }

    if (opts.auto_connect != AUTO_CONNECT_DIRECT) {
        double start_time = 0.0;
        if (opts.auto_connect == AUTO_CONNECT_NEW) {
            struct serial_device_info devices[128];
            int count = scan_serial_devices(devices, 128);
            if (count > 0) {
                int latest_idx = 0;
                for (int i = 1; i < count; i++) {
                    if (devices[i].creation_time > devices[latest_idx].creation_time) {
                        latest_idx = i;
                    }
                }
                start_time = devices[latest_idx].creation_time;
            }
        }
        char *resolved = resolve_auto_connect_port(start_time);
        if (resolved) {
            if (opts.port) free(opts.port);
            opts.port = resolved;
        } else {
            if (sig_exit) {
                pinfo("Terminating...\r\n");
                cleanup(0, opts.noreset, opts.hangup);
                exit(EXIT_SUCCESS);
            }
            fatal("Could not resolve auto-connect port");
        }
    }


#ifdef UUCP_LOCK_DIR
    if ( ! opts.nolock ) uucp_lockname(UUCP_LOCK_DIR, opts.port);
    if ( uucp_lock() < 0 )
        fatal("cannot lock %s: %s", opts.port, strerror(errno));
#endif

    if (opts.log_filename) {
        log_fd = open(opts.log_filename,
                      O_CREAT | O_RDWR | O_APPEND,
                      S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH);
        if (log_fd < 0)
            fatal("cannot open %s: %s", opts.log_filename, strerror(errno));
    }

    if (!rfc2217_is_url(opts.port) && !opts.no_reconnect && opts.auto_connect == AUTO_CONNECT_DIRECT) {
        if ((r = wait_for_file(opts.port)) < 0) {
            if (sig_exit) {
                pinfo("Terminating...\r\n");
                cleanup(0, opts.noreset, opts.hangup);
                exit(EXIT_SUCCESS);
            }
            fatal("could not wait for %s to appear: %s", opts.port, strerror(-r));
        }
    }

    rfc_mode = rfc2217_is_url(opts.port);
    tty_fd = rfc_mode ? rfc2217_open(opts.port, opts.baud, opts.parity, opts.databits,
                                     opts.stopbits, opts.flow, !opts.lower_dtr, !opts.lower_rts)
                      : open(opts.port, O_RDWR | O_NONBLOCK | O_NOCTTY);
    if (tty_fd < 0) {
        if (!opts.no_reconnect) {
            pinfo("Error: cannot open %s: %s\r\n", opts.port, strerror(errno));
            pinfo("Retry ...\r\n");
            sleep(1);
            goto reconnect_loop;
        } else {
            fatal("cannot open %s: %s", opts.port, strerror(errno));
        }
    }

#ifdef USE_FLOCK
    if ( ! rfc_mode && ! opts.nolock ) {
        r = flock(tty_fd, LOCK_EX | LOCK_NB);
        if ( r < 0 )
            fatal("cannot lock %s: %s", opts.port, strerror(errno));
    }
#endif

    if (rfc_mode) {
        r = 0;
    } else if ( opts.noinit ) {
        r = term_add(tty_fd);
    } else {
        r = term_set(tty_fd,
                     1,              /* raw mode. */
                     opts.baud,      /* baud rate. */
                     opts.parity,    /* parity. */
                     opts.databits,  /* data bits. */
                     opts.stopbits,  /* stop bits. */
                     opts.flow,      /* flow control. */
                     1,              /* local or modem */
                     !opts.noreset); /* hup-on-close. */
    }
    if ( r < 0 )
        fatal("failed to add port: %s", term_strerror(term_errno, errno));
    /* Set DTR and RTS status, as quickly as possible after opening
       the serial port (i.e. before configuring it) */
    set_dtr_rts();
    r = rfc_mode ? 0 : term_apply(tty_fd, 0);
    if ( r < 0 )
        fatal("failed to config port: %s",
              term_strerror(term_errno, errno));
    /* Set DTR and RTS status *again* after configuring the port. On
       some systems term_apply() resets the status of DTR and / or
       RTS */
    set_dtr_rts();

    set_tty_write_sz(rfc_mode ? rfc2217_get_baudrate(tty_fd) : term_get_baudrate(tty_fd, NULL));

    /* Check for settings mismatch and print warning */
    if ( !opts.quiet && !opts.noinit && show_status(1) != 0 ) {
        pinfo("!! Settings mismatch !!");
        if ( ! opts.noescape )
            pinfo(" Type [C-%c] [C-%c] to see actual port settings",
                  KEYC(opts.escape), KEYC(KEY_STATUS));
        pinfo("\r\n");
    }

    if ( ! opts.exit ) {
        if ( isatty(STI) ) {
            r = term_add(STI);
            if ( r < 0 && term_errno != TERM_EEXISTS )
                fatal("failed to add I/O device: %s",
                      term_strerror(term_errno, errno));
            if ( r >= 0 ) {
                term_set_raw(STI);
                r = term_apply(STI, 0);
                if ( r < 0 )
                    fatal("failed to set I/O device to raw mode: %s",
                          term_strerror(term_errno, errno));
            }
        } else {
            pinfo("!! STDIN is not a TTY !! Continue anyway...\r\n");
        }
    } else {
        close(STI);
    }

    /* Allocate output buffer with initial size */
    tty_q.buff = calloc(TTY_Q_SZ_MIN, sizeof(*tty_q.buff));
    if ( ! tty_q.buff )
        fatal("out of memory");
    tty_q.sz = TTY_Q_SZ_MIN;
    tty_q.len = 0;

    /* Prime output buffer with initstring */
    if ( opts.initstring ) {
        if ( opts.noinit ) {
            pinfo("Ignoring init-string (--noinit)\r\n");
        } else {
            int l;
            l = strlen(opts.initstring);
            if ( tty_q_push(opts.initstring, l) != l ) {
                fatal("initstring too long!");
            }
        }
    }

#ifndef NO_HELP
    if ( ! opts.noescape ) {
        pinfo("Type [C-%c] [C-%c] to see available commands\r\n",
              KEYC(opts.escape), KEYC(KEY_HELP));
    }
#endif
    pinfo("Terminal ready\r\n");

    /* Enter main processing loop */
    ler = loop();

    /* Terminating picocom */
    pinfo("\r\n");
    pinfo("Terminating...\r\n");

    if (!opts.no_reconnect && ler == LE_RECONNECT) {
        pinfo("\r\npicocom: Port disconnected. Reconnecting...\r\n");
        if (tty_fd >= 0) {
            if (rfc_mode) rfc2217_close(tty_fd); else { term_erase(tty_fd); close(tty_fd); }
            tty_fd = -1;
        }
        if (log_fd >= 0) {
            close(log_fd);
            log_fd = -1;
        }
        if (tty_q.buff) {
            free(tty_q.buff);
            tty_q.buff = NULL;
        }
        term_remove(STI);
#ifdef UUCP_LOCK_DIR
        uucp_unlock();
#endif
        sleep(1);
        goto reconnect_loop;
    }

    if ( ler == LE_CMD || ler == LE_SIGNAL )
        cleanup(0 /* drain */, opts.noreset, opts.hangup);
    else
        cleanup(1 /* drain */, opts.noreset, opts.hangup);

    if ( ler == LE_SIGNAL ) {
        pinfo("Picocom was killed\r\n");
        xcode = EXIT_FAILURE;
    } else {
        pinfo("Thanks for using picocom\r\n");
    }

    return xcode;
}

/**********************************************************************/

/*
 * Local Variables:
 * mode:c
 * tab-width: 4
 * c-basic-offset: 4
 * End:
 */
