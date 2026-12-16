/* history.h - in-memory command history, persisted to a file. */
#ifndef MYSHELL_HISTORY_H
#define MYSHELL_HISTORY_H

#define HISTORY_MAX 1000

void history_add(const char *line);
int history_len(void);
const char *history_get(int idx); /* 0 = oldest */
int history_base(void);           /* number shown for idx 0 */
void history_clear(void);
void history_load(const char *path);
void history_save(const char *path);

/* Bash-style history expansion: !!, !N, !-N, !prefix.
 * Returns 0 if nothing changed (*out = NULL), 1 if expanded (*out owned),
 * -1 on "event not found" (message printed). */
int history_expand(const char *line, char **out);

#endif
