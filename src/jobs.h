/* jobs.h - job table, process-group management and child reaping. */
#ifndef MYSHELL_JOBS_H
#define MYSHELL_JOBS_H

#include <signal.h>
#include <stddef.h>
#include <sys/types.h>
#include <termios.h>

typedef struct {
    pid_t pid;
    int status;    /* raw wait status */
    int completed;
    int stopped;
} Process;

typedef struct Job {
    int id;            /* the N in %N */
    pid_t pgid;
    char *text;        /* command line shown by `jobs` */
    Process *procs;
    int nprocs;
    int background;    /* launched with & (or resumed with bg) */
    int notified;      /* user told about its current stop/finish */
    int has_tmodes;
    struct termios tmodes; /* terminal modes saved when it stopped */
    struct Job *next;
} Job;

extern volatile sig_atomic_t sigchld_pending;

Job *job_new(const char *text, int background);
void job_add_process(Job *j, pid_t pid);
void job_remove(Job *j);
void jobs_clear_all(void); /* forget every job (used in subshell children) */

int job_is_stopped(const Job *j);   /* all procs done or stopped, >=1 stopped */
int job_is_completed(const Job *j); /* every process has terminated */
int job_exit_status(const Job *j);  /* shell-style status of the last process */

/* Blocks until `j` stops or completes. */
void job_wait(Job *j);

/* Gives the terminal to `j` (if job control), waits, takes it back.
 * Returns the job's status; removes the job unless it stopped. */
int job_foreground(Job *j, int cont);
void job_background(Job *j, int cont);

/* Non-blocking reap of every child that changed state. */
void jobs_reap(void);
/* Prints Done/Stopped notices for background jobs and drops finished ones. */
void jobs_notify(void);

Job *job_find(const char *spec); /* "%1", "1", "%+", "%%", "%-", NULL=current */
Job *jobs_first(void);
int jobs_any_stopped(void);
int jobs_count(void);
char job_mark(const Job *j); /* '+', '-' or ' ' */
const char *job_state_string(const Job *j, char *buf, size_t bufsz);

/* Sends `sig` to the job (its process group under job control). */
int job_signal(Job *j, int sig);

/* SIGHUP+SIGCONT every job (used when an interactive shell exits). */
void jobs_hangup_all(void);

#endif
