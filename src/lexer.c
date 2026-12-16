/* lexer.c - a small hand-written state machine tokenizer.
 *
 * Quote handling: single quotes, double quotes and backslash escapes are
 * recognised only to find word *boundaries*; their characters are copied
 * verbatim into the token so the expander can interpret them later.
 */
#include "lexer.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

void tl_init(TokenList *tl) {
    tl->len = 0;
    tl->cap = 16;
    tl->items = xmalloc(tl->cap * sizeof(Token));
}

void tl_push(TokenList *tl, Token t) {
    if (tl->len == tl->cap) {
        tl->cap *= 2;
        tl->items = xrealloc(tl->items, tl->cap * sizeof(Token));
    }
    tl->items[tl->len++] = t;
}

void tl_free(TokenList *tl) {
    for (size_t i = 0; i < tl->len; i++)
        free(tl->items[i].text);
    free(tl->items);
    tl->items = NULL;
    tl->len = tl->cap = 0;
}

static void push_op(TokenList *out, TokType type, const char *spelling,
                    size_t start, size_t end) {
    Token t = {0};
    t.type = type;
    t.text = xstrdup(spelling);
    t.start = start;
    t.end = end;
    tl_push(out, t);
}

static void push_redir(TokenList *out, RedirKind kind, int fd,
                       const char *line, size_t start, size_t end) {
    Token t = {0};
    t.type = TK_REDIR;
    t.text = xstrndup(line + start, end - start);
    t.rkind = kind;
    t.rfd = fd;
    t.start = start;
    t.end = end;
    tl_push(out, t);
}

static int is_meta(char c) {
    return c == '|' || c == '&' || c == ';' || c == '<' || c == '>' ||
           c == '(' || c == ')' || c == ' ' || c == '\t' || c == '\n';
}

/* Lex a redirection operator starting at line[*i] ('<' or '>').
 * `fd` is the explicit IO number, or -1 when none was given. */
static LexStatus lex_redir(const char *line, size_t *i, size_t start, int fd,
                           TokenList *out, const char **err) {
    size_t p = *i;
    if (line[p] == '<') {
        if (line[p + 1] == '<') {
            *err = "here-documents (<<) are not supported";
            return LEX_ERROR;
        }
        if (line[p + 1] == '&') {
            p += 2;
            push_redir(out, R_DUP, fd < 0 ? 0 : fd, line, start, p);
        } else {
            p += 1;
            push_redir(out, R_IN, fd < 0 ? 0 : fd, line, start, p);
        }
    } else { /* '>' */
        if (line[p + 1] == '>') {
            p += 2;
            push_redir(out, R_APPEND, fd < 0 ? 1 : fd, line, start, p);
        } else if (line[p + 1] == '&') {
            p += 2;
            push_redir(out, R_DUP, fd < 0 ? 1 : fd, line, start, p);
        } else if (line[p + 1] == '|') {
            p += 2;
            push_redir(out, R_OUT, fd < 0 ? 1 : fd, line, start, p);
        } else {
            p += 1;
            push_redir(out, R_OUT, fd < 0 ? 1 : fd, line, start, p);
        }
    }
    *i = p;
    return LEX_OK;
}

LexStatus lex(const char *line, TokenList *out, const char **err) {
    size_t i = 0;
    *err = NULL;

    for (;;) {
        /* Skip blanks; a backslash-newline pair is a line continuation. */
        while (line[i] == ' ' || line[i] == '\t' ||
               (line[i] == '\\' && line[i + 1] == '\n')) {
            i += (line[i] == '\\') ? 2 : 1;
        }
        char c = line[i];
        size_t start = i;

        if (c == '\0') {
            push_op(out, TK_EOF, "newline", i, i);
            return LEX_OK;
        }
        if (c == '#') { /* comment to end of line */
            while (line[i] && line[i] != '\n')
                i++;
            continue;
        }
        if (c == '\n' || c == ';') {
            i++;
            push_op(out, TK_SEMI, c == ';' ? ";" : "newline", start, i);
            continue;
        }
        if (c == '|') {
            if (line[i + 1] == '|') {
                i += 2;
                push_op(out, TK_OR, "||", start, i);
            } else {
                i += 1;
                push_op(out, TK_PIPE, "|", start, i);
            }
            continue;
        }
        if (c == '&') {
            if (line[i + 1] == '&') {
                i += 2;
                push_op(out, TK_AND, "&&", start, i);
            } else if (line[i + 1] == '>') {
                int append = line[i + 2] == '>';
                i += append ? 3 : 2;
                push_redir(out, append ? R_BOTH_APPEND : R_BOTH, 1, line,
                           start, i);
            } else {
                i += 1;
                push_op(out, TK_AMP, "&", start, i);
            }
            continue;
        }
        if (c == '<' || c == '>') {
            if (lex_redir(line, &i, start, -1, out, err) != LEX_OK)
                return LEX_ERROR;
            continue;
        }
        if (c == '(' || c == ')') {
            *err = "subshells and grouping with ( ) are not supported";
            return LEX_ERROR;
        }

        /* IO number: digits immediately followed by '<' or '>' (e.g. 2>). */
        if (isdigit((unsigned char)c)) {
            size_t j = i;
            while (isdigit((unsigned char)line[j]))
                j++;
            if ((line[j] == '<' || line[j] == '>') && j - i <= 4) {
                int fd = atoi(line + i);
                i = j;
                if (lex_redir(line, &i, start, fd, out, err) != LEX_OK)
                    return LEX_ERROR;
                continue;
            }
        }

        /* A word: read until an unquoted metacharacter. */
        while (line[i] && !is_meta(line[i])) {
            if (line[i] == '\\') {
                if (line[i + 1] == '\0')
                    return LEX_INCOMPLETE;
                i += 2;
            } else if (line[i] == '\'') {
                i++;
                while (line[i] && line[i] != '\'')
                    i++;
                if (!line[i])
                    return LEX_INCOMPLETE;
                i++;
            } else if (line[i] == '"') {
                i++;
                while (line[i] && line[i] != '"') {
                    if (line[i] == '\\' && line[i + 1])
                        i++;
                    i++;
                }
                if (!line[i])
                    return LEX_INCOMPLETE;
                i++;
            } else {
                i++;
            }
        }
        Token t = {0};
        t.type = TK_WORD;
        t.start = start;
        t.end = i;
        /* Drop backslash-newline continuations from inside the word. */
        StrBuf sb;
        sb_init(&sb);
        int in_single = 0, in_double = 0;
        for (size_t k = start; k < i; k++) {
            if (line[k] == '\'' && !in_double)
                in_single = !in_single;
            else if (line[k] == '"' && !in_single)
                in_double = !in_double;
            if (!in_single && line[k] == '\\' && line[k + 1] == '\n') {
                k++;
                continue;
            }
            if (!in_single && line[k] == '\\' && k + 1 < i) {
                sb_putc(&sb, line[k]);
                sb_putc(&sb, line[++k]);
                continue;
            }
            sb_putc(&sb, line[k]);
        }
        t.text = sb_take(&sb);
        sb_free(&sb);
        tl_push(out, t);
    }
}
