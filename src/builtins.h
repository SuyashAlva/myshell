/* builtins.h - commands that run inside the shell process. */
#ifndef MYSHELL_BUILTINS_H
#define MYSHELL_BUILTINS_H

int is_builtin(const char *name);
int run_builtin(int argc, char **argv);
const char *builtin_name_at(int i); /* NULL past the end */

/* Builtins whose NAME=value arguments must not be field-split/globbed. */
int builtin_takes_assignments(const char *name);

const char *alias_get(const char *name);
const char *alias_name_at(int i); /* NULL past the end */
void aliases_free(void);

#endif
