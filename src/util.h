/* util.h - small allocation helpers and growable string / vector types. */
#ifndef MYSHELL_UTIL_H
#define MYSHELL_UTIL_H

#include <stddef.h>

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);

/* Growable, always NUL-terminated byte string. */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_putc(StrBuf *sb, char c);
void sb_puts(StrBuf *sb, const char *s);
void sb_putn(StrBuf *sb, const char *s, size_t n);
void sb_clear(StrBuf *sb);
char *sb_take(StrBuf *sb); /* returns owned string, resets sb */
void sb_free(StrBuf *sb);

/* Growable, NULL-terminated vector of owned strings (argv-compatible). */
typedef struct {
    char **items;
    size_t len;
    size_t cap;
} StrVec;

void sv_init(StrVec *sv);
void sv_push(StrVec *sv, char *owned);
void sv_free(StrVec *sv);

/* Returns 1 if s is a valid shell identifier ([A-Za-z_][A-Za-z0-9_]*). */
int is_identifier(const char *s);
int is_identifier_n(const char *s, size_t n);

#endif
