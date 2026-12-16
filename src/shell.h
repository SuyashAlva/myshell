/* shell.h - global shell state shared between modules. */
#ifndef MYSHELL_SHELL_H
#define MYSHELL_SHELL_H

#include <sys/types.h>
#include <termios.h>

#define SHELL_NAME "myshell"

typedef struct {
    int interactive;        /* reading commands from a terminal */
    int job_control;        /* process groups + terminal handoff enabled */
    int tty_fd;             /* controlling terminal (job control only) */
    pid_t shell_pgid;
    struct termios shell_tmodes;
    int last_status;        /* $? */
    pid_t last_bg_pid;      /* $! */
    int exit_requested;     /* set by `exit` */
    int exit_code;
    int interrupted;        /* a foreground job died from SIGINT */
    int stopped_jobs_warned;
    char **pos_args;        /* $0 .. $n */
    int npos_args;
    char *self_path;        /* absolute path of this shell's binary */
} Shell;

extern Shell sh;

/* Runs a complete command line (lex, alias, parse, execute).
 * Returns the exit status of the last command. */
int run_line(const char *line);

/* In a freshly forked child: restores the signal dispositions the shell
 * inherited, undoing the shell's own handlers and ignores. */
void signals_restore_for_child(void);

/* Runs every line of an open file descriptor as commands (used for
 * scripts, `source`, and rc files). Returns the last status. */
int run_fd(int fd);

#endif
