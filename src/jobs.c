/* jobs.c - job table and child process bookkeeping.
 *
 * Design: the SIGCHLD handler only sets a flag (it is async-signal-safe
 * that way). The actual reaping happens with waitpid() from normal
 * control flow: before every prompt, whenever the line editor's read() is
 * interrupted by SIGCHLD, and while waiting for a foreground job. Every
 * child is therefore reaped promptly and no zombies accumulate.
 */
#include "jobs.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "shell.h"
#include "util.h"

volatile sig_atomic_t sigchld_pending;

/* Recency order for the +/- markers: bumped when a job is created,
 * stopped or continued. */
typedef struct {
    Job *job;
    unsigned long seq;
} SeqEntry;

static Job *jobs;
static unsigned long seq_counter;
static SeqEntry *seqs;
static size_t nseqs;

static unsigned long *seq_slot(const Job *j) {
    for (size_t i = 0; i < nseqs; i++)
        if (seqs[i].job == j)
            return &seqs[i].seq;
    return NULL;
}

static void bump(const Job *j) {
    unsigned long *s = seq_slot(j);
    if (s)
        *s = ++seq_counter;
}

Job *job_new(const char *text, int background) {
    int id = 1;
    for (Job *j = jobs; j; j = j->next)
        if (j->id >= id)
            id = j->id + 1;
    Job *nj = xmalloc(sizeof(Job));
    memset(nj, 0, sizeof(*nj));
    nj->id = id;
    nj->text = xstrdup(text);
    nj->background = background;
    Job **pp = &jobs;
    while (*pp)
        pp = &(*pp)->next;
    *pp = nj;
    seqs = xrealloc(seqs, (nseqs + 1) * sizeof(SeqEntry));
    seqs[nseqs].job = nj;
    seqs[nseqs].seq = ++seq_counter;
    nseqs++;
    return nj;
}

void job_add_process(Job *j, pid_t pid) {
    j->procs = xrealloc(j->procs, (j->nprocs + 1) * sizeof(Process));
    Process *p = &j->procs[j->nprocs++];
    p->pid = pid;
    p->status = 0;
    p->completed = 0;
    p->stopped = 0;
    if (j->nprocs == 1)
        j->pgid = pid;
}

void job_remove(Job *j) {
    Job **pp = &jobs;
    while (*pp && *pp != j)
        pp = &(*pp)->next;
    if (*pp)
        *pp = j->next;
    for (size_t i = 0; i < nseqs; i++) {
        if (seqs[i].job == j) {
            seqs[i] = seqs[--nseqs];
            break;
        }
    }
    free(j->text);
    free(j->procs);
    free(j);
}

void jobs_clear_all(void) {
    while (jobs)
        job_remove(jobs);
    free(seqs);
    seqs = NULL;
    nseqs = 0;
}

int job_is_completed(const Job *j) {
    for (int i = 0; i < j->nprocs; i++)
        if (!j->procs[i].completed)
            return 0;
    return 1;
}

int job_is_stopped(const Job *j) {
    int any_stopped = 0;
    for (int i = 0; i < j->nprocs; i++) {
        if (!j->procs[i].completed && !j->procs[i].stopped)
            return 0;
        if (j->procs[i].stopped)
            any_stopped = 1;
    }
    return any_stopped;
}

static int status_to_code(int st) {
    if (WIFEXITED(st))
        return WEXITSTATUS(st);
    if (WIFSIGNALED(st))
        return 128 + WTERMSIG(st);
    if (WIFSTOPPED(st))
        return 128 + WSTOPSIG(st);
    return 0;
}

int job_exit_status(const Job *j) {
    if (j->nprocs == 0)
        return 0;
    return status_to_code(j->procs[j->nprocs - 1].status);
}

/* Records a status change reported by waitpid(). */
static void mark_status(pid_t pid, int st) {
    for (Job *j = jobs; j; j = j->next) {
        for (int i = 0; i < j->nprocs; i++) {
            Process *p = &j->procs[i];
            if (p->pid != pid)
                continue;
            if (WIFSTOPPED(st)) {
                p->stopped = 1;
                p->status = st;
                j->notified = 0;
                bump(j);
            } else if (WIFCONTINUED(st)) {
                p->stopped = 0;
            } else {
                p->completed = 1;
                p->stopped = 0;
                p->status = st;
                if (job_is_completed(j))
                    j->notified = 0;
            }
            return;
        }
    }
}

void jobs_reap(void) {
    int st;
    pid_t pid;
    sigchld_pending = 0;
    while ((pid = waitpid(-1, &st, WNOHANG | WUNTRACED | WCONTINUED)) > 0)
        mark_status(pid, st);
}

void job_wait(Job *j) {
    while (!job_is_stopped(j) && !job_is_completed(j)) {
        int st;
        pid_t pid = waitpid(-1, &st, WUNTRACED);
        if (pid < 0) {
            if (errno == EINTR)
                continue;
            /* ECHILD: nothing left to wait for; treat the job as done. */
            for (int i = 0; i < j->nprocs; i++)
                j->procs[i].completed = 1;
            break;
        }
        mark_status(pid, st);
    }
}

int job_signal(Job *j, int sig) {
    if (sh.job_control && j->pgid > 0)
        return kill(-j->pgid, sig);
    int r = 0;
    for (int i = 0; i < j->nprocs; i++)
        if (!j->procs[i].completed && kill(j->procs[i].pid, sig) < 0)
            r = -1;
    return r;
}

static void continue_job(Job *j) {
    for (int i = 0; i < j->nprocs; i++)
        j->procs[i].stopped = 0;
    j->notified = 0;
    bump(j);
    job_signal(j, SIGCONT);
}

int job_foreground(Job *j, int cont) {
    j->background = 0;
    if (sh.job_control) {
        tcsetpgrp(sh.tty_fd, j->pgid);
        if (cont && j->has_tmodes)
            tcsetattr(sh.tty_fd, TCSADRAIN, &j->tmodes);
    }
    if (cont)
        continue_job(j);

    job_wait(j);

    if (sh.job_control) {
        tcsetpgrp(sh.tty_fd, sh.shell_pgid);
        if (tcgetattr(sh.tty_fd, &j->tmodes) == 0)
            j->has_tmodes = 1;
        tcsetattr(sh.tty_fd, TCSADRAIN, &sh.shell_tmodes);
    }

    int status = job_exit_status(j);
    if (job_is_stopped(j)) {
        j->background = 1;
        j->notified = 1;
        if (sh.interactive) {
            fprintf(stderr, "\n[%d]%c  %-24s%s\n", j->id, job_mark(j),
                    "Stopped", j->text);
        }
        return status;
    }

    /* Report abnormal termination like bash does. */
    for (int i = 0; i < j->nprocs; i++) {
        int st = j->procs[i].status;
        if (WIFSIGNALED(st) && WTERMSIG(st) == SIGINT)
            sh.interrupted = 1;
    }
    const Process *last = &j->procs[j->nprocs - 1];
    if (sh.interactive && WIFSIGNALED(last->status)) {
        int sig = WTERMSIG(last->status);
        if (sig == SIGINT) {
            fputc('\n', stderr);
        } else if (sig != SIGPIPE) {
            fprintf(stderr, "%s%s\n", strsignal(sig),
                    WCOREDUMP(last->status) ? " (core dumped)" : "");
        }
    }
    job_remove(j);
    return status;
}

void job_background(Job *j, int cont) {
    j->background = 1;
    if (cont)
        continue_job(j);
}

const char *job_state_string(const Job *j, char *buf, size_t bufsz) {
    if (job_is_stopped(j))
        return "Stopped";
    if (!job_is_completed(j))
        return "Running";
    int st = j->procs[j->nprocs - 1].status;
    if (WIFSIGNALED(st)) {
        snprintf(buf, bufsz, "%s", strsignal(WTERMSIG(st)));
        return buf;
    }
    if (WIFEXITED(st) && WEXITSTATUS(st) != 0) {
        snprintf(buf, bufsz, "Exit %d", WEXITSTATUS(st));
        return buf;
    }
    return "Done";
}

char job_mark(const Job *j) {
    const Job *cur = NULL, *prev = NULL;
    unsigned long cs = 0, ps = 0;
    for (size_t i = 0; i < nseqs; i++) {
        if (seqs[i].seq > cs) {
            prev = cur;
            ps = cs;
            cur = seqs[i].job;
            cs = seqs[i].seq;
        } else if (seqs[i].seq > ps) {
            prev = seqs[i].job;
            ps = seqs[i].seq;
        }
    }
    if (j == cur)
        return '+';
    if (j == prev)
        return '-';
    return ' ';
}

void jobs_notify(void) {
    Job *j = jobs;
    while (j) {
        Job *next = j->next;
        char buf[64];
        if (job_is_completed(j)) {
            if (sh.interactive)
                fprintf(stderr, "[%d]%c  %-24s%s\n", j->id, job_mark(j),
                        job_state_string(j, buf, sizeof buf), j->text);
            job_remove(j);
        } else if (job_is_stopped(j) && !j->notified) {
            if (sh.interactive)
                fprintf(stderr, "[%d]%c  %-24s%s\n", j->id, job_mark(j),
                        "Stopped", j->text);
            j->notified = 1;
        }
        j = next;
    }
}

Job *jobs_first(void) {
    return jobs;
}

int jobs_count(void) {
    int n = 0;
    for (Job *j = jobs; j; j = j->next)
        n++;
    return n;
}

int jobs_any_stopped(void) {
    for (Job *j = jobs; j; j = j->next)
        if (job_is_stopped(j))
            return 1;
    return 0;
}

Job *job_find(const char *spec) {
    if (!spec || strcmp(spec, "%+") == 0 || strcmp(spec, "%%") == 0 ||
        strcmp(spec, "%") == 0) {
        for (Job *j = jobs; j; j = j->next)
            if (job_mark(j) == '+')
                return j;
        return NULL;
    }
    if (strcmp(spec, "%-") == 0) {
        for (Job *j = jobs; j; j = j->next)
            if (job_mark(j) == '-')
                return j;
        return NULL;
    }
    const char *p = spec[0] == '%' ? spec + 1 : spec;
    char *end;
    long id = strtol(p, &end, 10);
    if (*p && *end == '\0') {
        for (Job *j = jobs; j; j = j->next)
            if (j->id == id)
                return j;
        return NULL;
    }
    if (spec[0] == '%') { /* %prefix: job whose command starts with it */
        for (Job *j = jobs; j; j = j->next)
            if (strncmp(j->text, p, strlen(p)) == 0)
                return j;
    }
    return NULL;
}

void jobs_hangup_all(void) {
    for (Job *j = jobs; j; j = j->next) {
        job_signal(j, SIGHUP);
        if (job_is_stopped(j))
            job_signal(j, SIGCONT);
    }
}
