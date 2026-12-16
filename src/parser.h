/* parser.h - builds a command list (AST) from tokens.
 *
 * Grammar:
 *   list     := and_or ( (';' | '&') and_or )* [ ';' | '&' ]
 *   and_or   := pipeline ( ('&&' | '||') pipeline )*
 *   pipeline := command ( '|' command )*
 *   command  := ( WORD | REDIR WORD )+
 */
#ifndef MYSHELL_PARSER_H
#define MYSHELL_PARSER_H

#include "lexer.h"

typedef struct Redir {
    RedirKind kind;
    int fd;
    char *target; /* raw word, expanded at execution time */
    struct Redir *next;
} Redir;

typedef struct {
    char **words; /* raw words, NULL-terminated */
    int nwords;
    Redir *redirs;
} Command;

typedef struct {
    Command *cmds;
    int ncmds;
    char *text; /* source text, used as the job title */
} Pipeline;

typedef enum { OP_AND, OP_OR } AndOrOp;

typedef struct {
    Pipeline *pipes;
    int npipes;
    AndOrOp *ops; /* ops[i] joins pipes[i] and pipes[i+1] */
    int background;
    char *text;
} AndOr;

typedef struct {
    AndOr *items;
    int n;
} CmdList;

/* Parses tokens (from lex) of `src`. Returns 0 on success; on a syntax
 * error returns -1 and stores the offending token's spelling in *bad. */
int parse(const TokenList *toks, const char *src, CmdList *out,
          const char **bad);
void cmdlist_free(CmdList *l);

/* Expands aliases in command position in-place. Returns 0, or -1 if an
 * alias value fails to lex (message in *err). */
int expand_aliases(TokenList *toks, const char **err);

#endif
