/* util.c - allocation helpers and growable containers. */
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        perror("myshell: malloc");
        exit(1);
    }
    return p;
}

void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        perror("myshell: realloc");
        exit(1);
    }
    return q;
}

char *xstrdup(const char *s) {
    return xstrndup(s, strlen(s));
}

char *xstrndup(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

void sb_init(StrBuf *sb) {
    sb->cap = 16;
    sb->len = 0;
    sb->data = xmalloc(sb->cap);
    sb->data[0] = '\0';
}

static void sb_reserve(StrBuf *sb, size_t extra) {
    if (sb->len + extra + 1 > sb->cap) {
        while (sb->len + extra + 1 > sb->cap)
            sb->cap *= 2;
        sb->data = xrealloc(sb->data, sb->cap);
    }
}

void sb_putc(StrBuf *sb, char c) {
    sb_reserve(sb, 1);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

void sb_putn(StrBuf *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void sb_puts(StrBuf *sb, const char *s) {
    sb_putn(sb, s, strlen(s));
}

void sb_clear(StrBuf *sb) {
    sb->len = 0;
    sb->data[0] = '\0';
}

char *sb_take(StrBuf *sb) {
    char *s = sb->data;
    sb_init(sb);
    return s;
}

void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = sb->cap = 0;
}

void sv_init(StrVec *sv) {
    sv->cap = 8;
    sv->len = 0;
    sv->items = xmalloc(sv->cap * sizeof(char *));
    sv->items[0] = NULL;
}

void sv_push(StrVec *sv, char *owned) {
    if (sv->len + 2 > sv->cap) {
        sv->cap *= 2;
        sv->items = xrealloc(sv->items, sv->cap * sizeof(char *));
    }
    sv->items[sv->len++] = owned;
    sv->items[sv->len] = NULL;
}

void sv_free(StrVec *sv) {
    if (!sv->items)
        return;
    for (size_t i = 0; i < sv->len; i++)
        free(sv->items[i]);
    free(sv->items);
    sv->items = NULL;
    sv->len = sv->cap = 0;
}

int is_identifier_n(const char *s, size_t n) {
    if (n == 0 || !(isalpha((unsigned char)s[0]) || s[0] == '_'))
        return 0;
    for (size_t i = 1; i < n; i++)
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_'))
            return 0;
    return 1;
}

int is_identifier(const char *s) {
    return is_identifier_n(s, strlen(s));
}
