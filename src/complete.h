/* complete.h - Tab completion of commands and file names. */
#ifndef MYSHELL_COMPLETE_H
#define MYSHELL_COMPLETE_H

#include <stddef.h>

#include "util.h"

/* Finds completions for the word that ends at `pos` in `line`.
 * *word_start receives where that word begins. Candidates are unescaped
 * full words, sorted and unique; directories end in '/'. */
void complete_candidates(const char *line, size_t pos, size_t *word_start,
                         StrVec *out);

/* Backslash-escapes shell metacharacters in a completed word. */
char *complete_escape(const char *word);

#endif
