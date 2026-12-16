/* expand.c - turns raw words into argv fields.
 *
 * Two buffers are built in parallel for each field:
 *   lit - the literal text after quote removal
 *   pat - a glob(3) pattern where quoted metacharacters are backslash
 *         escaped, so that  "*.c"  never globs but  *.c  does.
 */
#include "expand.h"

#include <ctype.h>
#include <glob.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "shell.h"
#include "vars.h"

typedef struct {
    StrBuf lit;
    StrBuf pat;
    int have_field; /* a field exists even if empty (e.g. "") */
    int has_glob;   /* an unquoted glob metacharacter was seen */
    int nosplit;    /* expand_single mode */
    StrVec *out;
} Exp;

static void add_quoted(Exp *e, char c) {
    sb_putc(&e->lit, c);
    if (strchr("*?[]\\", c))
        sb_putc(&e->pat, '\\');
    sb_putc(&e->pat, c);
    e->have_field = 1;
}

static void add_unquoted(Exp *e, char c) {
    if (e->nosplit) {
        add_quoted(e, c);
        return;
    }
    sb_putc(&e->lit, c);
    sb_putc(&e->pat, c);
    if (c == '*' || c == '?' || c == '[')
        e->has_glob = 1;
    e->have_field = 1;
}

static void push_field(Exp *e) {
    if (!e->have_field)
        return;
    int pushed = 0;
    if (e->has_glob) {
        glob_t g;
        if (glob(e->pat.data, 0, NULL, &g) == 0) {
            for (size_t i = 0; i < g.gl_pathc; i++)
                sv_push(e->out, xstrdup(g.gl_pathv[i]));
            pushed = 1;
        }
        globfree(&g);
    }
    if (!pushed) /* no match: keep the word literally (POSIX behaviour) */
        sv_push(e->out, xstrdup(e->lit.data));
    sb_clear(&e->lit);
    sb_clear(&e->pat);
    e->have_field = 0;
    e->has_glob = 0;
}

/* Appends the value of an expansion. Unquoted values are field-split on
 * whitespace and may glob; quoted values are taken literally. */
static void add_value(Exp *e, const char *val, int quoted) {
    if (quoted || e->nosplit) {
        for (const char *p = val; *p; p++)
            add_quoted(e, *p);
        if (quoted)
            e->have_field = 1;
        return;
    }
    for (const char *p = val; *p; p++) {
        if (*p == ' ' || *p == '\t' || *p == '\n')
            push_field(e);
        else
            add_unquoted(e, *p);
    }
}

static const char *special_var(char c, char *buf, size_t bufsz) {
    switch (c) {
    case '?':
        snprintf(buf, bufsz, "%d", sh.last_status);
        return buf;
    case '$':
        snprintf(buf, bufsz, "%ld", (long)getpid());
        return buf;
    case '!':
        if (sh.last_bg_pid <= 0)
            return "";
        snprintf(buf, bufsz, "%ld", (long)sh.last_bg_pid);
        return buf;
    case '#':
        snprintf(buf, bufsz, "%d", sh.npos_args > 0 ? sh.npos_args - 1 : 0);
        return buf;
    default:
        if (isdigit((unsigned char)c)) {
            int n = c - '0';
            return n < sh.npos_args ? sh.pos_args[n] : "";
        }
        return NULL;
    }
}

/* raw[*i] == '$'. Expands the variable and advances *i. */
static int expand_dollar(Exp *e, const char *raw, size_t *i, int quoted) {
    size_t p = *i + 1;
    char buf[32];
    const char *val;

    if (raw[p] == '{') {
        const char *close = strchr(raw + p + 1, '}');
        if (!close) {
            fprintf(stderr, SHELL_NAME ": bad substitution: missing '}'\n");
            return -1;
        }
        size_t n = (size_t)(close - (raw + p + 1));
        char *name = xstrndup(raw + p + 1, n);
        if (n == 1 && (val = special_var(name[0], buf, sizeof buf)) != NULL) {
            /* ${?} ${#} ${1} ... */
        } else if (is_identifier(name)) {
            val = var_get(name);
        } else {
            fprintf(stderr, SHELL_NAME ": ${%s}: bad substitution\n", name);
            free(name);
            return -1;
        }
        free(name);
        add_value(e, val ? val : "", quoted);
        *i = (size_t)(close - raw) + 1;
        return 0;
    }
    if (isalpha((unsigned char)raw[p]) || raw[p] == '_') {
        size_t s = p;
        while (isalnum((unsigned char)raw[p]) || raw[p] == '_')
            p++;
        char *name = xstrndup(raw + s, p - s);
        val = var_get(name);
        free(name);
        add_value(e, val ? val : "", quoted);
        *i = p;
        return 0;
    }
    if (raw[p] && (val = special_var(raw[p], buf, sizeof buf)) != NULL) {
        add_value(e, val, quoted);
        *i = p + 1;
        return 0;
    }
    /* A lone '$' is literal. */
    if (quoted)
        add_quoted(e, '$');
    else
        add_unquoted(e, '$');
    *i = p;
    return 0;
}

/* Leading ~ or ~user. Returns the number of raw bytes consumed. */
static size_t expand_tilde(Exp *e, const char *raw) {
    size_t n = 1;
    while (raw[n] && raw[n] != '/') {
        /* Quoted or special characters disable tilde expansion. */
        if (!(isalnum((unsigned char)raw[n]) || raw[n] == '_' ||
              raw[n] == '-' || raw[n] == '.'))
            return 0;
        n++;
    }
    const char *home = NULL;
    if (n == 1) {
        home = var_get("HOME");
        if (!home) {
            struct passwd *pw = getpwuid(getuid());
            home = pw ? pw->pw_dir : NULL;
        }
    } else {
        char *user = xstrndup(raw + 1, n - 1);
        struct passwd *pw = getpwnam(user);
        free(user);
        home = pw ? pw->pw_dir : NULL;
    }
    if (!home)
        return 0;
    for (const char *p = home; *p; p++)
        add_quoted(e, *p);
    return n;
}

static int do_expand(Exp *e, const char *raw) {
    size_t i = 0;
    if (raw[0] == '~')
        i = expand_tilde(e, raw);

    while (raw[i]) {
        char c = raw[i];
        if (c == '\\') {
            if (raw[i + 1]) {
                add_quoted(e, raw[i + 1]);
                i += 2;
            } else {
                add_quoted(e, '\\');
                i++;
            }
        } else if (c == '\'') {
            i++;
            e->have_field = 1;
            while (raw[i] && raw[i] != '\'')
                add_quoted(e, raw[i++]);
            if (raw[i])
                i++;
        } else if (c == '"') {
            i++;
            e->have_field = 1;
            while (raw[i] && raw[i] != '"') {
                if (raw[i] == '\\' && raw[i + 1] &&
                    strchr("\"\\$`", raw[i + 1])) {
                    add_quoted(e, raw[i + 1]);
                    i += 2;
                } else if (raw[i] == '$') {
                    if (expand_dollar(e, raw, &i, 1) < 0)
                        return -1;
                } else {
                    add_quoted(e, raw[i++]);
                }
            }
            if (raw[i])
                i++;
        } else if (c == '$') {
            if (expand_dollar(e, raw, &i, 0) < 0)
                return -1;
        } else {
            add_unquoted(e, c);
            i++;
        }
    }
    return 0;
}

int expand_word(const char *raw, StrVec *out) {
    Exp e;
    sb_init(&e.lit);
    sb_init(&e.pat);
    e.have_field = e.has_glob = e.nosplit = 0;
    e.out = out;
    int r = do_expand(&e, raw);
    if (r == 0)
        push_field(&e);
    sb_free(&e.lit);
    sb_free(&e.pat);
    return r;
}

char *expand_single(const char *raw) {
    Exp e;
    sb_init(&e.lit);
    sb_init(&e.pat);
    e.have_field = e.has_glob = 0;
    e.nosplit = 1;
    e.out = NULL;
    char *res = NULL;
    if (do_expand(&e, raw) == 0)
        res = xstrdup(e.lit.data);
    sb_free(&e.lit);
    sb_free(&e.pat);
    return res;
}

int is_assignment(const char *raw) {
    const char *eq = strchr(raw, '=');
    return eq && is_identifier_n(raw, (size_t)(eq - raw));
}
