/* expand.h - word expansion: tilde, $variables, quote removal, field
 * splitting of unquoted expansions, and pathname globbing. */
#ifndef MYSHELL_EXPAND_H
#define MYSHELL_EXPAND_H

#include "util.h"

/* Expands one raw word, appending zero or more fields to `out`.
 * Returns 0, or -1 on error (message already printed). */
int expand_word(const char *raw, StrVec *out);

/* Expands a word to exactly one string with no field splitting or
 * globbing (used for assignment values). Returns NULL on error. */
char *expand_single(const char *raw);

/* Returns 1 if `raw` has the shape NAME=... (an assignment word). */
int is_assignment(const char *raw);

#endif
