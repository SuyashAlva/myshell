/* exec.c - the process executor.
 *
 * For a pipeline  a | b | c  the shell creates n-1 pipes and forks n
 * children. Every child joins one process group (the job), wires its
 * stdin/stdout with dup2(), applies its own redirections, then execv()s.
 * The parent closes each pipe end as soon as the children that need it
 * exist; leaving a write end open would make the reader wait forever for
 * an EOF that never comes.
 */
#include "exec.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "builtins.h"
#include "expand.h"
#include "jobs.h"
#include "shell.h"
#include "util.h"
#include "vars.h"

#define ERR(...) fprintf(stderr, SHELL_NAME ": " __VA_ARGS__)

typedef struct {
    RedirKind kind;
    int fd;
    char *target; /* expanded */
} XRedir;

typedef struct {
    StrVec argv;
    StrVec assigns; /* "NAME=value" prefix assignments, expanded */
    XRedir *redirs;
    int nredirs;
} Expanded;

/* ---------- PATH lookup ---------- */

static int is_executable_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
           access(path, X_OK) == 0;
}

char *find_in_path(const char *name) {
    if (!*name)
        return NULL;
    if (strchr(name, '/'))
        return is_executable_file(name) ? xstrdup(name) : NULL;
    const char *path = var_get("PATH");
    if (!path)
        path = "/usr/local/bin:/usr/bin:/bin";
    const char *p = path;
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t len = colon ? (size_t)(colon - p) : strlen(p);
        StrBuf sb;
        sb_init(&sb);
        if (len == 0)
            sb_putc(&sb, '.'); /* empty entry means the current directory */
        else
            sb_putn(&sb, p, len);
        sb_putc(&sb, '/');
        sb_puts(&sb, name);
        if (is_executable_file(sb.data))
            return sb.data;
        sb_free(&sb);
        if (!colon)
            return NULL;
        p = colon + 1;
    }
}

/* ---------- expansion of a whole command ---------- */

static void free_expanded(Expanded *x) {
    sv_free(&x->argv);
    sv_free(&x->assigns);
    for (int i = 0; i < x->nredirs; i++)
        free(x->redirs[i].target);
    free(x->redirs);
    memset(x, 0, sizeof(*x));
}

static int expand_command(const Command *c, Expanded *x) {
    memset(x, 0, sizeof(*x));
    sv_init(&x->argv);
    sv_init(&x->assigns);
    int i = 0;
    /* Leading NAME=value words are assignments, not the command. */
    for (; i < c->nwords && is_assignment(c->words[i]); i++) {
        char *v = expand_single(c->words[i]);
        if (!v)
            goto fail;
        sv_push(&x->assigns, v);
    }
    for (; i < c->nwords; i++) {
        if (x->argv.len > 0 && builtin_takes_assignments(x->argv.items[0]) &&
            is_assignment(c->words[i])) {
            char *v = expand_single(c->words[i]);
            if (!v)
                goto fail;
            sv_push(&x->argv, v);
        } else if (expand_word(c->words[i], &x->argv) < 0) {
            goto fail;
        }
    }
    int n = 0;
    for (Redir *r = c->redirs; r; r = r->next)
        n++;
    x->redirs = xmalloc((n ? n : 1) * sizeof(XRedir));
    for (Redir *r = c->redirs; r; r = r->next) {
        XRedir *xr = &x->redirs[x->nredirs];
        xr->kind = r->kind;
        xr->fd = r->fd;
        if (r->kind == R_DUP) {
            xr->target = expand_single(r->target);
            if (!xr->target)
                goto fail;
        } else {
            StrVec tmp;
            sv_init(&tmp);
            if (expand_word(r->target, &tmp) < 0) {
                sv_free(&tmp);
                goto fail;
            }
            if (tmp.len != 1) {
                ERR("%s: ambiguous redirect\n", r->target);
                sv_free(&tmp);
                goto fail;
            }
            xr->target = xstrdup(tmp.items[0]);
            sv_free(&tmp);
        }
        x->nredirs++;
    }
    return 0;
fail:
    free_expanded(x);
    return -1;
}

/* ---------- redirections ---------- */

static int apply_redirs(const Expanded *x) {
    for (int i = 0; i < x->nredirs; i++) {
        const XRedir *r = &x->redirs[i];
        int fd = -1;
        switch (r->kind) {
        case R_IN:
            fd = open(r->target, O_RDONLY);
            break;
        case R_OUT:
        case R_BOTH:
            fd = open(r->target, O_WRONLY | O_CREAT | O_TRUNC, 0666);
            break;
        case R_APPEND:
        case R_BOTH_APPEND:
            fd = open(r->target, O_WRONLY | O_CREAT | O_APPEND, 0666);
            break;
        case R_DUP: {
            if (strcmp(r->target, "-") == 0) {
                close(r->fd);
                continue;
            }
            char *end;
            long src = strtol(r->target, &end, 10);
            if (!*r->target || *end || src < 0 || src > 1024 ||
                fcntl((int)src, F_GETFD) < 0) {
                ERR("%s: Bad file descriptor\n", r->target);
                return -1;
            }
            if ((int)src != r->fd && dup2((int)src, r->fd) < 0) {
                ERR("dup2: %s\n", strerror(errno));
                return -1;
            }
            continue;
        }
        }
        if (fd < 0) {
            ERR("%s: %s\n", r->target, strerror(errno));
            return -1;
        }
        int dst = (r->kind == R_BOTH || r->kind == R_BOTH_APPEND) ? 1 : r->fd;
        if (fd != dst) {
            if (dup2(fd, dst) < 0) {
                ERR("dup2: %s\n", strerror(errno));
                close(fd);
                return -1;
            }
            close(fd);
        }
        if (r->kind == R_BOTH || r->kind == R_BOTH_APPEND) {
            if (dup2(1, 2) < 0) {
                ERR("dup2: %s\n", strerror(errno));
                return -1;
            }
        }
    }
    return 0;
}

/* Builtins run in the shell process, so redirections must be undone. */
typedef struct {
    int fd;
    int saved; /* -1: fd was closed before, close it on restore */
} SavedFd;

static int save_fds(const Expanded *x, SavedFd **out) {
    SavedFd *s = xmalloc((size_t)(x->nredirs * 2 + 1) * sizeof(SavedFd));
    int n = 0;
    for (int i = 0; i < x->nredirs; i++) {
        int fds[2] = {x->redirs[i].fd, -1};
        if (x->redirs[i].kind == R_BOTH || x->redirs[i].kind == R_BOTH_APPEND) {
            fds[0] = 1;
            fds[1] = 2;
        }
        for (int k = 0; k < 2 && fds[k] >= 0; k++) {
            int dup_already = 0;
            for (int m = 0; m < n; m++)
                if (s[m].fd == fds[k])
                    dup_already = 1;
            if (dup_already)
                continue;
            s[n].fd = fds[k];
            s[n].saved = fcntl(fds[k], F_DUPFD_CLOEXEC, 10);
            n++;
        }
    }
    *out = s;
    return n;
}

static void restore_fds(SavedFd *s, int n) {
    for (int i = n - 1; i >= 0; i--) {
        if (s[i].saved >= 0) {
            dup2(s[i].saved, s[i].fd);
            close(s[i].saved);
        } else {
            close(s[i].fd);
        }
    }
    free(s);
}

static int run_in_parent(Expanded *x) {
    fflush(stdout);
    fflush(stderr);
    SavedFd *saved;
    int nsaved = save_fds(x, &saved);
    int status;
    if (apply_redirs(x) < 0) {
        status = 1;
    } else if (x->argv.len == 0) {
        for (size_t i = 0; i < x->assigns.len; i++) {
            char *a = x->assigns.items[i];
            char *eq = strchr(a, '=');
            *eq = '\0';
            var_set(a, eq + 1);
            *eq = '=';
        }
        status = 0;
    } else {
        status = run_builtin((int)x->argv.len, x->argv.items);
    }
    fflush(stdout);
    fflush(stderr);
    restore_fds(saved, nsaved);
    return status;
}

/* ---------- child side ---------- */

static void child_setup(pid_t pgid, int background) {
    if (sh.job_control) {
        pid_t pid = getpid();
        if (pgid == 0)
            pgid = pid;
        setpgid(pid, pgid);
        if (!background)
            tcsetpgrp(sh.tty_fd, pgid);
    }
    /* Ignored signals stay ignored across exec, so put back what the
     * shell itself inherited (normally SIG_DFL). */
    signals_restore_for_child();
    if (background && !sh.job_control) {
        /* POSIX: async commands without job control ignore ^C. */
        signal(SIGINT, SIG_IGN);
        signal(SIGQUIT, SIG_IGN);
    }
}

static void exec_external(Expanded *x) {
    for (size_t i = 0; i < x->assigns.len; i++) {
        char *a = x->assigns.items[i];
        char *eq = strchr(a, '=');
        *eq = '\0';
        setenv(a, eq + 1, 1);
        *eq = '=';
    }
    const char *name = x->argv.items[0];
    char *path = strchr(name, '/') ? xstrdup(name) : find_in_path(name);
    if (!path) {
        ERR("%s: command not found\n", name);
        _exit(127);
    }
    execv(path, x->argv.items);
    int err = errno;
    if (err == ENOEXEC && sh.self_path) {
        /* A script without a #! line: run it with this shell, like bash. */
        StrVec av;
        sv_init(&av);
        sv_push(&av, xstrdup(sh.self_path));
        sv_push(&av, xstrdup(path));
        for (size_t i = 1; i < x->argv.len; i++)
            sv_push(&av, xstrdup(x->argv.items[i]));
        execv(sh.self_path, av.items);
        err = errno;
    }
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        ERR("%s: Is a directory\n", name);
        _exit(126);
    }
    ERR("%s: %s\n", name, strerror(err));
    _exit(err == ENOENT ? 127 : 126);
}

/* ---------- pipelines ---------- */

static int run_pipeline(Pipeline *pl, int background, const char *text) {
    int n = pl->ncmds;
    Expanded *xs = xmalloc((size_t)n * sizeof(Expanded));
    for (int i = 0; i < n; i++) {
        if (expand_command(&pl->cmds[i], &xs[i]) < 0) {
            for (int k = 0; k < i; k++)
                free_expanded(&xs[k]);
            free(xs);
            return 1;
        }
    }

    /* A lone builtin or bare assignment runs inside the shell itself. */
    if (n == 1 && !background &&
        (xs[0].argv.len == 0 || is_builtin(xs[0].argv.items[0]))) {
        int st = run_in_parent(&xs[0]);
        free_expanded(&xs[0]);
        free(xs);
        return st;
    }

    fflush(stdout);
    fflush(stderr);
    Job *j = job_new(text, background);
    int in_fd = -1;
    int fork_failed = 0;
    for (int i = 0; i < n; i++) {
        int pfd[2] = {-1, -1};
        if (i < n - 1 && pipe(pfd) < 0) {
            ERR("pipe: %s\n", strerror(errno));
            fork_failed = 1;
            break;
        }
        pid_t pid = fork();
        if (pid < 0) {
            ERR("fork: %s\n", strerror(errno));
            if (pfd[0] >= 0) {
                close(pfd[0]);
                close(pfd[1]);
            }
            fork_failed = 1;
            break;
        }
        if (pid == 0) {
            child_setup(j->pgid, background);
            if (in_fd >= 0) {
                dup2(in_fd, STDIN_FILENO);
                close(in_fd);
            } else if (background && !sh.job_control && i == 0) {
                int devnull = open("/dev/null", O_RDONLY);
                if (devnull >= 0) {
                    dup2(devnull, STDIN_FILENO);
                    if (devnull != STDIN_FILENO)
                        close(devnull);
                }
            }
            if (i < n - 1) {
                close(pfd[0]);
                dup2(pfd[1], STDOUT_FILENO);
                close(pfd[1]);
            }
            if (apply_redirs(&xs[i]) < 0)
                _exit(1);
            if (xs[i].argv.len == 0)
                _exit(0);
            if (is_builtin(xs[i].argv.items[0])) {
                int st = run_builtin((int)xs[i].argv.len, xs[i].argv.items);
                fflush(stdout);
                fflush(stderr);
                _exit(st);
            }
            exec_external(&xs[i]);
        }
        job_add_process(j, pid);
        if (sh.job_control)
            setpgid(pid, j->pgid); /* also done in the child: avoids a race */
        if (in_fd >= 0)
            close(in_fd);
        in_fd = -1;
        if (i < n - 1) {
            close(pfd[1]);
            in_fd = pfd[0];
        }
    }
    if (in_fd >= 0)
        close(in_fd);
    for (int i = 0; i < n; i++)
        free_expanded(&xs[i]);
    free(xs);

    if (j->nprocs == 0) {
        job_remove(j);
        return 1;
    }
    if (fork_failed) {
        /* Don't leave a half-built pipeline running. */
        job_signal(j, SIGTERM);
        job_signal(j, SIGCONT);
    }
    if (background) {
        sh.last_bg_pid = j->procs[j->nprocs - 1].pid;
        if (sh.interactive)
            fprintf(stderr, "[%d] %ld\n", j->id, (long)sh.last_bg_pid);
        return 0;
    }
    int st = job_foreground(j, 0);
    return fork_failed ? 1 : st;
}

static int run_andor(AndOr *ao) {
    int st = run_pipeline(&ao->pipes[0], 0, ao->pipes[0].text);
    sh.last_status = st;
    for (int i = 1; i < ao->npipes; i++) {
        if (sh.exit_requested || sh.interrupted)
            break;
        AndOrOp op = ao->ops[i - 1];
        if ((op == OP_AND && st == 0) || (op == OP_OR && st != 0)) {
            st = run_pipeline(&ao->pipes[i], 0, ao->pipes[i].text);
            sh.last_status = st;
        }
    }
    return st;
}

/* `a && b &` : run the whole AND-OR list in a forked copy of the shell. */
static void run_andor_background(AndOr *ao) {
    fflush(stdout);
    fflush(stderr);
    Job *j = job_new(ao->text, 1);
    pid_t pid = fork();
    if (pid < 0) {
        ERR("fork: %s\n", strerror(errno));
        job_remove(j);
        return;
    }
    if (pid == 0) {
        child_setup(0, 1);
        sh.job_control = 0;
        sh.interactive = 0;
        jobs_clear_all();
        int st = run_andor(ao);
        fflush(stdout);
        fflush(stderr);
        _exit(st);
    }
    job_add_process(j, pid);
    if (sh.job_control)
        setpgid(pid, pid);
    sh.last_bg_pid = pid;
    if (sh.interactive)
        fprintf(stderr, "[%d] %ld\n", j->id, (long)pid);
}

int run_list(CmdList *l) {
    sh.interrupted = 0;
    for (int i = 0; i < l->n; i++) {
        AndOr *ao = &l->items[i];
        if (ao->background) {
            if (ao->npipes == 1)
                run_pipeline(&ao->pipes[0], 1, ao->text);
            else
                run_andor_background(ao);
            sh.last_status = 0;
        } else {
            run_andor(ao);
        }
        if (sh.exit_requested || sh.interrupted)
            break;
    }
    return sh.last_status;
}
