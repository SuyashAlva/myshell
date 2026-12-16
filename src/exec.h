/* exec.h - runs parsed command lists: fork/exec, pipes, redirections. */
#ifndef MYSHELL_EXEC_H
#define MYSHELL_EXEC_H

#include "parser.h"

/* Searches $PATH for an executable regular file. Names containing '/'
 * are returned as-is if executable. Returns an owned string or NULL. */
char *find_in_path(const char *name);

/* Executes a parsed list; returns the status of the last command. */
int run_list(CmdList *l);

#endif
