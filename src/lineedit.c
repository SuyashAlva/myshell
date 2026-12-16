/* lineedit.c - raw-mode single-line editor with history and completion.
 *
 * The terminal is in raw mode only while a line is being edited; commands
 * always run with the terminal in its normal (cooked) mode.
 */
#include "lineedit.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "complete.h"
#include "history.h"
#include "util.h"

static void (*signal_hook)(void);
static int wakeup_fd = -1;
static int interrupted;

void le_set_wakeup_fd(int fd) {
    wakeup_fd = fd;
}

void le_set_signal_hook(void (*hook)(void)) {
    signal_hook = hook;
}

int le_interrupted(void) {
    return interrupted;
}

int le_supported(void) {
    const char *term = getenv("TERM");
    if (term && (strcmp(term, "dumb") == 0 || strcmp(term, "cons25") == 0))
        return 0;
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
}

typedef struct {
    StrBuf buf;
    size_t pos;         /* cursor byte offset */
    const char *prompt;
    size_t plen;        /* visible columns of the prompt */
    int hist_idx;
    char *saved;        /* the line being typed before history browsing */
    int last_was_tab;
} Editor;

static void out(const char *s, size_t n) {
    while (n > 0) {
        ssize_t w = write(STDOUT_FILENO, s, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        s += w;
        n -= (size_t)w;
    }
}

static void outs(const char *s) {
    out(s, strlen(s));
}

static int term_cols(void) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
        return ws.ws_col;
    return 80;
}

/* Visible width: skips ANSI escape sequences, counts UTF-8 code points. */
static size_t visible_width(const char *s, size_t n) {
    size_t w = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\x1b' && i + 1 < n && s[i + 1] == '[') {
            i += 2;
            while (i < n && !((s[i] >= 'A' && s[i] <= 'Z') ||
                              (s[i] >= 'a' && s[i] <= 'z')))
                i++;
            continue;
        }
        if (((unsigned char)s[i] & 0xC0) != 0x80)
            w++;
    }
    return w;
}

static size_t prev_char(const Editor *e, size_t p) {
    if (p == 0)
        return 0;
    p--;
    while (p > 0 && ((unsigned char)e->buf.data[p] & 0xC0) == 0x80)
        p--;
    return p;
}

static size_t next_char(const Editor *e, size_t p) {
    if (p >= e->buf.len)
        return e->buf.len;
    p++;
    while (p < e->buf.len && ((unsigned char)e->buf.data[p] & 0xC0) == 0x80)
        p++;
    return p;
}

static void refresh(Editor *e) {
    size_t cols = (size_t)term_cols();
    size_t start = 0, end = e->buf.len;
    /* Scroll horizontally so the cursor stays visible. */
    while (start < e->pos &&
           e->plen + visible_width(e->buf.data + start, e->pos - start) >= cols)
        start = next_char(e, start);
    while (end > e->pos &&
           e->plen + visible_width(e->buf.data + start, end - start) > cols)
        end = prev_char(e, end);

    StrBuf s;
    sb_init(&s);
    sb_puts(&s, "\r");
    sb_puts(&s, e->prompt);
    sb_putn(&s, e->buf.data + start, end - start);
    sb_puts(&s, "\x1b[0K\r");
    size_t col = e->plen + visible_width(e->buf.data + start, e->pos - start);
    if (col > 0) {
        char seq[32];
        snprintf(seq, sizeof seq, "\x1b[%zuC", col);
        sb_puts(&s, seq);
    }
    out(s.data, s.len);
    sb_free(&s);
}

static void insert(Editor *e, const char *s, size_t n) {
    StrBuf nb;
    sb_init(&nb);
    sb_putn(&nb, e->buf.data, e->pos);
    sb_putn(&nb, s, n);
    sb_puts(&nb, e->buf.data + e->pos);
    sb_free(&e->buf);
    e->buf = nb;
    e->pos += n;
}

static void delete_range(Editor *e, size_t from, size_t to) {
    if (to <= from)
        return;
    memmove(e->buf.data + from, e->buf.data + to, e->buf.len - to + 1);
    e->buf.len -= to - from;
    if (e->pos > to)
        e->pos -= to - from;
    else if (e->pos > from)
        e->pos = from;
}

static void set_line(Editor *e, const char *s) {
    sb_clear(&e->buf);
    sb_puts(&e->buf, s);
    e->pos = e->buf.len;
}

static void history_move(Editor *e, int dir) {
    int len = history_len();
    if (len == 0)
        return;
    int idx = e->hist_idx + dir;
    if (idx < 0 || idx > len)
        return;
    if (e->hist_idx == len) { /* leaving the line being typed */
        free(e->saved);
        e->saved = xstrdup(e->buf.data);
    }
    e->hist_idx = idx;
    set_line(e, idx == len ? (e->saved ? e->saved : "") : history_get(idx));
}

static void show_candidates(Editor *e, StrVec *c) {
    size_t maxw = 0;
    for (size_t i = 0; i < c->len; i++) {
        size_t w = strlen(c->items[i]);
        if (w > maxw)
            maxw = w;
    }
    size_t colw = maxw + 2;
    size_t cols = (size_t)term_cols();
    size_t ncols = cols / colw ? cols / colw : 1;
    size_t shown = c->len > 200 ? 200 : c->len;
    size_t nrows = (shown + ncols - 1) / ncols;
    StrBuf s;
    sb_init(&s);
    sb_puts(&s, "\r\n");
    for (size_t r = 0; r < nrows; r++) {
        for (size_t col = 0; col < ncols; col++) {
            size_t i = col * nrows + r;
            if (i >= shown)
                continue;
            /* Show just the last path component, like bash. */
            const char *name = c->items[i];
            size_t len = strlen(name);
            const char *disp = name;
            for (size_t k = 0; k + 1 < len; k++)
                if (name[k] == '/')
                    disp = name + k + 1;
            sb_puts(&s, disp);
            if (col + 1 < ncols)
                for (size_t pad = strlen(disp); pad < colw; pad++)
                    sb_putc(&s, ' ');
        }
        sb_puts(&s, "\r\n");
    }
    if (shown < c->len) {
        char more[64];
        snprintf(more, sizeof more, "... and %zu more\r\n", c->len - shown);
        sb_puts(&s, more);
    }
    out(s.data, s.len);
    sb_free(&s);
    refresh(e);
}

static void complete(Editor *e) {
    size_t ws;
    StrVec c;
    complete_candidates(e->buf.data, e->pos, &ws, &c);
    if (c.len == 0) {
        outs("\x07");
    } else if (c.len == 1) {
        char *esc = complete_escape(c.items[0]);
        size_t elen = strlen(esc);
        int is_dir = elen > 0 && esc[elen - 1] == '/';
        delete_range(e, ws, e->pos);
        e->pos = ws;
        insert(e, esc, elen);
        if (!is_dir)
            insert(e, " ", 1);
        free(esc);
    } else {
        /* Extend to the longest common prefix of all candidates. */
        size_t lcp = strlen(c.items[0]);
        for (size_t i = 1; i < c.len; i++) {
            size_t k = 0;
            while (k < lcp && c.items[i][k] == c.items[0][k])
                k++;
            lcp = k;
        }
        char *prefix = xstrndup(c.items[0], lcp);
        char *esc = complete_escape(prefix);
        size_t cur = e->pos - ws;
        if (strlen(esc) > cur) {
            delete_range(e, ws, e->pos);
            e->pos = ws;
            insert(e, esc, strlen(esc));
        } else if (e->last_was_tab) {
            show_candidates(e, &c);
        } else {
            outs("\x07");
        }
        free(prefix);
        free(esc);
    }
    sv_free(&c);
}

/* Reads one byte. While waiting, services signals: poll() is never
 * transparently restarted, and the self-pipe makes wakeups race-free.
 * Returns -1 on EOF/error. */
static int read_byte(void) {
    for (;;) {
        struct pollfd fds[2];
        fds[0].fd = STDIN_FILENO;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = wakeup_fd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;
        int r = poll(fds, wakeup_fd >= 0 ? 2 : 1, -1);
        if (r < 0) {
            if (errno == EINTR) {
                if (signal_hook)
                    signal_hook();
                continue;
            }
            return -1;
        }
        if (wakeup_fd >= 0 && (fds[1].revents & POLLIN)) {
            char drain[64];
            while (read(wakeup_fd, drain, sizeof drain) > 0)
                ;
            if (signal_hook)
                signal_hook();
        }
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            unsigned char c;
            ssize_t n = read(STDIN_FILENO, &c, 1);
            if (n == 1)
                return c;
            if (n == 0)
                return -1;
            if (errno == EINTR || errno == EAGAIN)
                continue;
            return -1;
        }
    }
}

char *le_readline(const char *prompt) {
    struct termios orig, raw;
    interrupted = 0;
    if (tcgetattr(STDIN_FILENO, &orig) < 0)
        return NULL;
    raw = orig;
    raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_cflag |= CS8;
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) < 0)
        return NULL;

    Editor e;
    memset(&e, 0, sizeof e);
    sb_init(&e.buf);
    e.prompt = prompt;
    e.plen = visible_width(prompt, strlen(prompt));
    e.hist_idx = history_len();
    outs(prompt);

    char *result = NULL;
    for (;;) {
        int c = read_byte();
        int was_tab = e.last_was_tab;
        e.last_was_tab = 0;
        if (c < 0) { /* EOF on the terminal */
            if (e.buf.len > 0) {
                outs("\r\n");
                result = sb_take(&e.buf);
            }
            break;
        }
        switch (c) {
        case '\r':
        case '\n':
            e.pos = e.buf.len;
            refresh(&e);
            outs("\r\n");
            result = sb_take(&e.buf);
            goto done;
        case 3: /* Ctrl-C */
            outs("^C\r\n");
            interrupted = 1;
            result = xstrdup("");
            goto done;
        case 4: /* Ctrl-D */
            if (e.buf.len == 0)
                goto done; /* EOF */
            delete_range(&e, e.pos, next_char(&e, e.pos));
            break;
        case 127:
        case 8: /* Backspace */
            delete_range(&e, prev_char(&e, e.pos), e.pos);
            break;
        case 9: /* Tab */
            e.last_was_tab = was_tab;
            complete(&e);
            e.last_was_tab = 1;
            break;
        case 1: /* Ctrl-A */
            e.pos = 0;
            break;
        case 5: /* Ctrl-E */
            e.pos = e.buf.len;
            break;
        case 2: /* Ctrl-B */
            e.pos = prev_char(&e, e.pos);
            break;
        case 6: /* Ctrl-F */
            e.pos = next_char(&e, e.pos);
            break;
        case 11: /* Ctrl-K: kill to end */
            delete_range(&e, e.pos, e.buf.len);
            break;
        case 21: /* Ctrl-U: kill to start */
            delete_range(&e, 0, e.pos);
            break;
        case 23: { /* Ctrl-W: kill previous word */
            size_t p = e.pos;
            while (p > 0 && e.buf.data[p - 1] == ' ')
                p--;
            while (p > 0 && e.buf.data[p - 1] != ' ')
                p--;
            delete_range(&e, p, e.pos);
            break;
        }
        case 12: /* Ctrl-L */
            outs("\x1b[H\x1b[2J");
            break;
        case 16: /* Ctrl-P */
            history_move(&e, -1);
            break;
        case 14: /* Ctrl-N */
            history_move(&e, 1);
            break;
        case 27: { /* escape sequence */
            int s0 = read_byte();
            int s1 = s0 < 0 ? -1 : read_byte();
            if (s0 == '[') {
                if (s1 >= '0' && s1 <= '9') {
                    int s2 = read_byte();
                    if (s2 == '~') {
                        if (s1 == '3')
                            delete_range(&e, e.pos, next_char(&e, e.pos));
                        else if (s1 == '1' || s1 == '7')
                            e.pos = 0;
                        else if (s1 == '4' || s1 == '8')
                            e.pos = e.buf.len;
                    }
                } else if (s1 == 'A') {
                    history_move(&e, -1);
                } else if (s1 == 'B') {
                    history_move(&e, 1);
                } else if (s1 == 'C') {
                    e.pos = next_char(&e, e.pos);
                } else if (s1 == 'D') {
                    e.pos = prev_char(&e, e.pos);
                } else if (s1 == 'H') {
                    e.pos = 0;
                } else if (s1 == 'F') {
                    e.pos = e.buf.len;
                }
            } else if (s0 == 'O') {
                if (s1 == 'H')
                    e.pos = 0;
                else if (s1 == 'F')
                    e.pos = e.buf.len;
            }
            break;
        }
        default:
            if (c >= 32) {
                char ch = (char)c;
                insert(&e, &ch, 1);
            }
            break;
        }
        refresh(&e);
    }
done:
    tcsetattr(STDIN_FILENO, TCSADRAIN, &orig);
    sb_free(&e.buf);
    free(e.saved);
    return result;
}
