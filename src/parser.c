/* parser.c - recursive-descent parser over the token list. */
#include "parser.h"

#include <stdlib.h>
#include <string.h>

#include "builtins.h"
#include "util.h"

typedef struct {
    const TokenList *toks;
    size_t pos;
    const char *src;
} Parser;

static Token *peek(Parser *p) {
    return &p->toks->items[p->pos];
}

/* After | && || a command may continue on the next line. */
static void skip_newlines(Parser *p) {
    while (peek(p)->type == TK_SEMI && strcmp(peek(p)->text, "newline") == 0)
        p->pos++;
}

static void free_command(Command *c) {
    for (int i = 0; i < c->nwords; i++)
        free(c->words[i]);
    free(c->words);
    Redir *r = c->redirs;
    while (r) {
        Redir *n = r->next;
        free(r->target);
        free(r);
        r = n;
    }
}

static void free_pipeline(Pipeline *pl) {
    for (int i = 0; i < pl->ncmds; i++)
        free_command(&pl->cmds[i]);
    free(pl->cmds);
    free(pl->text);
}

static void free_andor(AndOr *ao) {
    for (int i = 0; i < ao->npipes; i++)
        free_pipeline(&ao->pipes[i]);
    free(ao->pipes);
    free(ao->ops);
    free(ao->text);
}

void cmdlist_free(CmdList *l) {
    for (int i = 0; i < l->n; i++)
        free_andor(&l->items[i]);
    free(l->items);
    l->items = NULL;
    l->n = 0;
}

static char *span_text(Parser *p, size_t from_tok, size_t to_tok) {
    size_t s = p->toks->items[from_tok].start;
    size_t e = p->toks->items[to_tok].end;
    if (e < s)
        e = s;
    return xstrndup(p->src + s, e - s);
}

static int parse_command(Parser *p, Command *c, const char **bad) {
    memset(c, 0, sizeof(*c));
    int cap = 4;
    c->words = xmalloc(cap * sizeof(char *));
    Redir **tail = &c->redirs;
    int items = 0;
    for (;;) {
        Token *t = peek(p);
        if (t->type == TK_WORD) {
            if (c->nwords + 2 > cap) {
                cap *= 2;
                c->words = xrealloc(c->words, cap * sizeof(char *));
            }
            c->words[c->nwords++] = xstrdup(t->text);
            p->pos++;
            items++;
        } else if (t->type == TK_REDIR) {
            Token *target = &p->toks->items[p->pos + 1];
            if (target->type != TK_WORD) {
                c->words[c->nwords] = NULL;
                *bad = target->text;
                return -1;
            }
            Redir *r = xmalloc(sizeof(Redir));
            r->kind = t->rkind;
            r->fd = t->rfd;
            r->target = xstrdup(target->text);
            r->next = NULL;
            *tail = r;
            tail = &r->next;
            p->pos += 2;
            items++;
        } else {
            break;
        }
    }
    c->words[c->nwords] = NULL;
    if (items == 0) {
        *bad = peek(p)->text;
        return -1;
    }
    return 0;
}

static int parse_pipeline(Parser *p, Pipeline *pl, const char **bad) {
    memset(pl, 0, sizeof(*pl));
    size_t first = p->pos;
    int cap = 2;
    pl->cmds = xmalloc(cap * sizeof(Command));
    for (;;) {
        if (pl->ncmds == cap) {
            cap *= 2;
            pl->cmds = xrealloc(pl->cmds, cap * sizeof(Command));
        }
        if (parse_command(p, &pl->cmds[pl->ncmds], bad) < 0) {
            free_command(&pl->cmds[pl->ncmds]);
            free_pipeline(pl); /* earlier commands, array, text */
            memset(pl, 0, sizeof(*pl));
            return -1;
        }
        pl->ncmds++;
        if (peek(p)->type != TK_PIPE)
            break;
        p->pos++;
        skip_newlines(p);
    }
    pl->text = span_text(p, first, p->pos - 1);
    return 0;
}

static int parse_andor(Parser *p, AndOr *ao, const char **bad) {
    memset(ao, 0, sizeof(*ao));
    size_t first = p->pos;
    int cap = 2;
    ao->pipes = xmalloc(cap * sizeof(Pipeline));
    ao->ops = xmalloc(cap * sizeof(AndOrOp));
    for (;;) {
        if (ao->npipes == cap) {
            cap *= 2;
            ao->pipes = xrealloc(ao->pipes, cap * sizeof(Pipeline));
            ao->ops = xrealloc(ao->ops, cap * sizeof(AndOrOp));
        }
        if (parse_pipeline(p, &ao->pipes[ao->npipes], bad) < 0)
            return -1;
        ao->npipes++;
        TokType tt = peek(p)->type;
        if (tt != TK_AND && tt != TK_OR)
            break;
        ao->ops[ao->npipes - 1] = (tt == TK_AND) ? OP_AND : OP_OR;
        p->pos++;
        skip_newlines(p);
    }
    ao->text = span_text(p, first, p->pos - 1);
    return 0;
}

int parse(const TokenList *toks, const char *src, CmdList *out,
          const char **bad) {
    Parser p = {toks, 0, src};
    out->items = NULL;
    out->n = 0;
    int cap = 0;

    for (;;) {
        /* Blank separators (empty lines inside -c strings) are allowed. */
        skip_newlines(&p);
        if (peek(&p)->type == TK_EOF)
            break;
        if (out->n == cap) {
            cap = cap ? cap * 2 : 4;
            out->items = xrealloc(out->items, cap * sizeof(AndOr));
        }
        AndOr *ao = &out->items[out->n];
        if (parse_andor(&p, ao, bad) < 0) {
            free_andor(ao);
            cmdlist_free(out);
            return -1;
        }
        out->n++;
        Token *t = peek(&p);
        if (t->type == TK_AMP || t->type == TK_SEMI) {
            ao->background = (t->type == TK_AMP);
            p.pos++;
        } else if (t->type != TK_EOF) {
            *bad = t->text;
            cmdlist_free(out);
            return -1;
        }
    }
    return 0;
}

/* ---------- alias expansion ---------- */

static int name_in(char **set, int n, const char *name) {
    for (int i = 0; i < n; i++)
        if (strcmp(set[i], name) == 0)
            return 1;
    return 0;
}

int expand_aliases(TokenList *toks, const char **err) {
    size_t i = 0;
    int cmdpos = 1;
    char **used = NULL; /* alias names already expanded at this position */
    int nused = 0;
    int ret = 0;

    while (i < toks->len && toks->items[i].type != TK_EOF) {
        Token *t = &toks->items[i];
        if (t->type == TK_WORD && cmdpos) {
            const char *val = alias_get(t->text);
            if (val && !name_in(used, nused, t->text)) {
                TokenList sub;
                tl_init(&sub);
                LexStatus st = lex(val, &sub, err);
                if (st != LEX_OK) {
                    if (st == LEX_INCOMPLETE)
                        *err = "alias value has an unterminated quote";
                    tl_free(&sub);
                    ret = -1;
                    break;
                }
                used = xrealloc(used, (nused + 1) * sizeof(char *));
                used[nused++] = xstrdup(t->text);
                /* Replace token i by sub's tokens (minus the trailing EOF). */
                size_t nnew = sub.len - 1;
                size_t ostart = t->start, oend = t->end;
                free(t->text);
                size_t newlen = toks->len - 1 + nnew;
                if (newlen > toks->cap) {
                    toks->cap = newlen + 8;
                    toks->items = xrealloc(toks->items, toks->cap * sizeof(Token));
                }
                memmove(&toks->items[i + nnew], &toks->items[i + 1],
                        (toks->len - i - 1) * sizeof(Token));
                for (size_t k = 0; k < nnew; k++) {
                    Token nt = sub.items[k];
                    nt.start = ostart;
                    nt.end = oend;
                    nt.from_alias = 1;
                    toks->items[i + k] = nt;
                }
                free(sub.items[sub.len - 1].text); /* the EOF token */
                free(sub.items);
                toks->len = newlen;
                continue; /* re-examine position i (chained aliases) */
            }
            cmdpos = 0;
            i++;
        } else if (t->type == TK_REDIR) {
            i += 2; /* skip the redirection target */
        } else if (t->type == TK_PIPE || t->type == TK_AND || t->type == TK_OR ||
                   t->type == TK_SEMI || t->type == TK_AMP) {
            cmdpos = 1;
            if (!t->from_alias) { /* operators from aliases can't reset */
                for (int k = 0; k < nused; k++)
                    free(used[k]);
                nused = 0;
            }
            i++;
        } else {
            i++;
        }
    }
    for (int k = 0; k < nused; k++)
        free(used[k]);
    free(used);
    return ret;
}
