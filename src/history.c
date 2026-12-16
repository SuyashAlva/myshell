/* history.c - a bounded ring of previous command lines. */
#include "history.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "shell.h"
#include "util.h"

static char *entries[HISTORY_MAX];
static int count;
static int base = 1; /* history number of entries[0] */

void history_add(const char *line) {
    /* Skip blank lines and immediate duplicates. */
    const char *p = line;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '\0')
        return;
    if (count > 0 && strcmp(entries[count - 1], line) == 0)
        return;
    if (count == HISTORY_MAX) {
        free(entries[0]);
        memmove(entries, entries + 1, (HISTORY_MAX - 1) * sizeof(char *));
        count--;
        base++;
    }
    entries[count++] = xstrdup(line);
}

int history_len(void) {
    return count;
}

const char *history_get(int idx) {
    return (idx >= 0 && idx < count) ? entries[idx] : NULL;
}

int history_base(void) {
    return base;
}

void history_clear(void) {
    for (int i = 0; i < count; i++)
        free(entries[i]);
    count = 0;
    base = 1;
}

void history_load(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) {
        if (line[n - 1] == '\n')
            line[n - 1] = '\0';
        history_add(line);
    }
    free(line);
    fclose(f);
}

void history_save(const char *path) {
    mode_t old = umask(077); /* history may contain secrets */
    FILE *f = fopen(path, "w");
    umask(old);
    if (!f)
        return;
    for (int i = 0; i < count; i++) {
        /* Multi-line commands are stored on one line per entry. */
        for (const char *p = entries[i]; *p; p++)
            fputc(*p == '\n' ? ' ' : *p, f);
        fputc('\n', f);
    }
    fclose(f);
}

static const char *find_event(const char *line, size_t *i, char *errbuf,
                              size_t errsz) {
    size_t p = *i + 1; /* past '!' */
    if (line[p] == '!') {
        *i = p + 1;
        if (count == 0) {
            snprintf(errbuf, errsz, "!!");
            return NULL;
        }
        return entries[count - 1];
    }
    if (line[p] == '-' || (line[p] >= '0' && line[p] <= '9')) {
        int neg = line[p] == '-';
        size_t s = neg ? p + 1 : p;
        size_t e = s;
        while (line[e] >= '0' && line[e] <= '9')
            e++;
        if (e == s)
            return NULL; /* not an event designator */
        long n = strtol(line + s, NULL, 10);
        *i = e;
        long idx = neg ? count - n : n - base;
        if (idx < 0 || idx >= count) {
            snprintf(errbuf, errsz, "%.*s", (int)(e - p + 1), line + p - 1);
            return NULL;
        }
        return entries[idx];
    }
    /* !prefix */
    size_t e = p;
    while (line[e] && !strchr(" \t\n;|&<>()\"'", line[e]))
        e++;
    size_t len = e - p;
    *i = e;
    for (int k = count - 1; k >= 0; k--)
        if (strncmp(entries[k], line + p, len) == 0)
            return entries[k];
    snprintf(errbuf, errsz, "!%.*s", (int)len, line + p);
    return NULL;
}

int history_expand(const char *line, char **out) {
    StrBuf sb;
    sb_init(&sb);
    int changed = 0, in_single = 0;
    size_t i = 0;
    *out = NULL;
    while (line[i]) {
        char c = line[i];
        if (c == '\\' && !in_single && line[i + 1]) {
            sb_putc(&sb, c);
            sb_putc(&sb, line[i + 1]);
            i += 2;
            continue;
        }
        if (c == '\'')
            in_single = !in_single;
        char next = line[i + 1];
        if (c == '!' && !in_single && next && !strchr(" \t\n=(\"", next)) {
            char err[128] = "";
            size_t save = i;
            const char *ev = find_event(line, &i, err, sizeof err);
            if (ev) {
                sb_puts(&sb, ev);
                changed = 1;
                continue;
            }
            if (err[0]) {
                fprintf(stderr, SHELL_NAME ": %s: event not found\n", err);
                sb_free(&sb);
                return -1;
            }
            i = save; /* not a designator: keep the '!' literally */
        }
        sb_putc(&sb, c);
        i++;
    }
    if (!changed) {
        sb_free(&sb);
        return 0;
    }
    *out = sb_take(&sb);
    sb_free(&sb);
    return 1;
}
