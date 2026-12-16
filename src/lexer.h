/* lexer.h - turns a raw command line into tokens.
 *
 * Words are kept in their *raw* form (quotes and backslashes intact) so
 * that expansion can happen later, at execution time, exactly like a real
 * shell: `export X=1; echo $X` must see the new value of X.
 */
#ifndef MYSHELL_LEXER_H
#define MYSHELL_LEXER_H

#include <stddef.h>

typedef enum {
    TK_WORD,
    TK_PIPE,  /* |  */
    TK_AND,   /* && */
    TK_OR,    /* || */
    TK_SEMI,  /* ; or newline */
    TK_AMP,   /* &  */
    TK_REDIR, /* < > >> >& <& &> &>> (target is the following TK_WORD) */
    TK_EOF
} TokType;

typedef enum {
    R_IN,         /* [n]<  file   */
    R_OUT,        /* [n]>  file   */
    R_APPEND,     /* [n]>> file   */
    R_DUP,        /* [n]>& m, [n]<& m  (m may be "-" to close) */
    R_BOTH,       /* &>  file : stdout and stderr */
    R_BOTH_APPEND /* &>> file */
} RedirKind;

typedef struct {
    TokType type;
    char *text;      /* owned; raw word text, or operator spelling */
    RedirKind rkind; /* TK_REDIR only */
    int rfd;         /* TK_REDIR only: the file descriptor redirected */
    size_t start;    /* byte span in the source line (for job titles) */
    size_t end;
    int from_alias;  /* produced by alias expansion */
} Token;

typedef struct {
    Token *items;
    size_t len;
    size_t cap;
} TokenList;

typedef enum {
    LEX_OK,
    LEX_INCOMPLETE, /* unterminated quote or trailing backslash */
    LEX_ERROR
} LexStatus;

/* Tokenises `line` into `out` (which must be initialised with tl_init).
 * On LEX_ERROR, *err receives a static message. Always ends with TK_EOF
 * when LEX_OK is returned. */
LexStatus lex(const char *line, TokenList *out, const char **err);

void tl_init(TokenList *tl);
void tl_push(TokenList *tl, Token t);
void tl_free(TokenList *tl);

#endif
