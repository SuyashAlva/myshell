/* main.c - startup, signal setup and the Read-Eval-Print Loop.
 *
 * Usage:
 *   myshell                     interactive (or read commands from stdin)
 *   myshell -c 'cmd' [name [args...]]
 *   myshell script.sh [args...]
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "builtins.h"
#include "exec.h"
#include "history.h"
#include "jobs.h"
#include "lexer.h"
#include "lineedit.h"
#include "parser.h"
#include "shell.h"
#include "util.h"
#include "vars.h"

#define ERR(...) fprintf(stderr, SHELL_NAME ": " __VA_ARGS__)
#define MYSHELL_VERSION "1.0.0"

Shell sh;

/* ---------- signals ---------- */

static const int managed_signals[] = {SIGINT,  SIGQUIT, SIGTSTP, SIGTTIN,
                                      SIGTTOU, SIGTERM, SIGCHLD};
#define NMANAGED (sizeof managed_signals / sizeof managed_signals[0])
static struct sigaction original_actions[NMANAGED];
static int wakeup_pipe[2] = {-1, -1};

static void sigchld_handler(int sig) {
    (void)sig;
    int saved_errno = errno;
    sigchld_pending = 1;
    if (wakeup_pipe[1] >= 0) {
        ssize_t r = write(wakeup_pipe[1], "c", 1);
        (void)r; /* pipe full just means a wakeup is already pending */
    }
    errno = saved_errno;
}

void signals_restore_for_child(void) {
    for (size_t i = 0; i < NMANAGED; i++)
        sigaction(managed_signals[i], &original_actions[i], NULL);
}

static void set_disposition(int sig, void (*handler)(int)) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(sig, &sa, NULL);
}

static int make_cloexec_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL);
    return (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0 ||
            fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) ? -1 : 0;
}

static void init_signals(void) {
    for (size_t i = 0; i < NMANAGED; i++)
        sigaction(managed_signals[i], NULL, &original_actions[i]);
    if (pipe(wakeup_pipe) == 0) {
        if (make_cloexec_nonblock(wakeup_pipe[0]) < 0 ||
            make_cloexec_nonblock(wakeup_pipe[1]) < 0) {
            close(wakeup_pipe[0]);
            close(wakeup_pipe[1]);
            wakeup_pipe[0] = wakeup_pipe[1] = -1;
        }
    }
    set_disposition(SIGCHLD, sigchld_handler);
}

static void reap_hook(void) {
    if (sigchld_pending)
        jobs_reap();
}

/* Puts the shell in its own process group in the foreground of the
 * terminal, and ignores the job-control signals (children reset them). */
static void init_job_control(void) {
    int fd = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 10);
    if (fd < 0)
        return;
    pid_t fg;
    /* If we were started in the background, wait until we're foreground. */
    while ((fg = tcgetpgrp(fd)) >= 0 && fg != getpgrp())
        kill(-getpgrp(), SIGTTIN);
    if (fg < 0) {
        close(fd);
        return;
    }
    set_disposition(SIGINT, SIG_IGN);
    set_disposition(SIGQUIT, SIG_IGN);
    set_disposition(SIGTSTP, SIG_IGN);
    set_disposition(SIGTTIN, SIG_IGN);
    set_disposition(SIGTTOU, SIG_IGN);
    set_disposition(SIGTERM, SIG_IGN);

    pid_t pid = getpid();
    if (getpgrp() != pid && setpgid(pid, pid) < 0) {
        /* EPERM: we are a session leader; keep our current group. */
    }
    sh.shell_pgid = getpgrp();
    if (tcsetpgrp(fd, sh.shell_pgid) < 0 ||
        tcgetattr(fd, &sh.shell_tmodes) < 0) {
        close(fd);
        return;
    }
    sh.tty_fd = fd;
    sh.job_control = 1;
}

/* ---------- running text ---------- */

/* Is `s` a complete command, or does it need another line? Unterminated
 * quotes, a trailing backslash, and a trailing | && || all continue. */
static int line_is_complete(const char *s) {
    TokenList toks;
    tl_init(&toks);
    const char *err;
    LexStatus st = lex(s, &toks, &err);
    int complete = 1;
    if (st == LEX_INCOMPLETE) {
        complete = 0;
    } else if (st == LEX_OK && toks.len >= 2) {
        TokType last = toks.items[toks.len - 2].type;
        if (last == TK_PIPE || last == TK_AND || last == TK_OR)
            complete = 0;
    }
    tl_free(&toks);
    return complete;
}

int run_line(const char *line) {
    TokenList toks;
    tl_init(&toks);
    const char *err = NULL;
    LexStatus st = lex(line, &toks, &err);
    if (st != LEX_OK) {
        if (st == LEX_INCOMPLETE)
            ERR("syntax error: unexpected end of input (unterminated quote or trailing \\)\n");
        else
            ERR("syntax error: %s\n", err);
        tl_free(&toks);
        sh.last_status = 2;
        return 2;
    }
    if (expand_aliases(&toks, &err) < 0) {
        ERR("alias: %s\n", err);
        tl_free(&toks);
        sh.last_status = 2;
        return 2;
    }
    CmdList list;
    const char *bad = NULL;
    if (parse(&toks, line, &list, &bad) < 0) {
        ERR("syntax error near unexpected token `%s'\n", bad);
        tl_free(&toks);
        sh.last_status = 2;
        return 2;
    }
    tl_free(&toks);
    run_list(&list);
    cmdlist_free(&list);
    return sh.last_status;
}

/* Reads one line from fd a byte at a time, so that data after the newline
 * is left in the file for commands that share our stdin. */
static char *read_line_fd(int fd) {
    StrBuf sb;
    sb_init(&sb);
    int got_any = 0;
    for (;;) {
        char c;
        ssize_t r = read(fd, &c, 1);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        got_any = 1;
        if (c == '\n')
            break;
        sb_putc(&sb, c);
    }
    if (!got_any) {
        sb_free(&sb);
        return NULL;
    }
    char *s = sb_take(&sb);
    sb_free(&sb);
    return s;
}

/* Runs commands from a line source, one complete command at a time, so
 * that e.g. an alias defined on one line is usable on the next. */
typedef char *(*LineSource)(void *ctx);

static int run_lines(LineSource next, void *ctx) {
    StrBuf acc;
    sb_init(&acc);
    int have = 0;
    char *line;
    while (!sh.exit_requested && (line = next(ctx)) != NULL) {
        if (have)
            sb_putc(&acc, '\n');
        sb_puts(&acc, line);
        free(line);
        have = 1;
        if (!line_is_complete(acc.data))
            continue;
        run_line(acc.data);
        sb_clear(&acc);
        have = 0;
        jobs_reap();
        jobs_notify();
    }
    if (have && !sh.exit_requested)
        run_line(acc.data); /* reports the unterminated construct */
    sb_free(&acc);
    return sh.last_status;
}

static char *fd_source(void *ctx) {
    return read_line_fd(*(int *)ctx);
}

static char *string_source(void *ctx) {
    const char **pos = ctx;
    if (!*pos)
        return NULL;
    const char *nl = strchr(*pos, '\n');
    char *line;
    if (nl) {
        line = xstrndup(*pos, (size_t)(nl - *pos));
        *pos = nl + 1;
    } else {
        line = xstrdup(*pos);
        *pos = NULL;
    }
    return line;
}

int run_fd(int fd) {
    return run_lines(fd_source, &fd);
}

static int run_string(const char *s) {
    const char *pos = s;
    return run_lines(string_source, &pos);
}

/* ---------- interactive loop ---------- */

static char *build_prompt(int color) {
    char cwd[PATH_MAX];
    const char *dir = getcwd(cwd, sizeof cwd) ? cwd : "?";
    const char *home = var_get("HOME");
    StrBuf p;
    sb_init(&p);
    size_t hl = home ? strlen(home) : 0;
    char *shown;
    if (hl > 1 && strncmp(dir, home, hl) == 0 &&
        (dir[hl] == '\0' || dir[hl] == '/')) {
        StrBuf t;
        sb_init(&t);
        sb_putc(&t, '~');
        sb_puts(&t, dir + hl);
        shown = sb_take(&t);
        sb_free(&t);
    } else {
        shown = xstrdup(dir);
    }
    if (color) {
        sb_puts(&p, "\x1b[1;32m" SHELL_NAME "\x1b[0m:\x1b[1;34m");
        sb_puts(&p, shown);
        sb_puts(&p, sh.last_status == 0 ? "\x1b[0m$ " : "\x1b[0m\x1b[31m$\x1b[0m ");
    } else {
        sb_puts(&p, SHELL_NAME ":");
        sb_puts(&p, shown);
        sb_puts(&p, "$ ");
    }
    free(shown);
    char *r = sb_take(&p);
    sb_free(&p);
    return r;
}

static int use_editor;

static char *read_interactive(const char *prompt, int *interrupted) {
    *interrupted = 0;
    if (use_editor) {
        char *l = le_readline(prompt);
        *interrupted = l && le_interrupted();
        return l;
    }
    fputs(prompt, stderr);
    fflush(stderr);
    return read_line_fd(STDIN_FILENO);
}

static char *history_path(void) {
    const char *hf = var_get("HISTFILE");
    if (hf && *hf)
        return xstrdup(hf);
    const char *home = var_get("HOME");
    if (!home)
        return NULL;
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, home);
    sb_puts(&sb, "/.myshell_history");
    char *r = sb_take(&sb);
    sb_free(&sb);
    return r;
}

static void source_rc(void) {
    const char *home = var_get("HOME");
    if (!home)
        return;
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, home);
    sb_puts(&sb, "/.myshellrc");
    int fd = open(sb.data, O_RDONLY | O_CLOEXEC);
    sb_free(&sb);
    if (fd >= 0) {
        run_fd(fd);
        close(fd);
    }
}

static void interactive_loop(void) {
    use_editor = le_supported();
    le_set_signal_hook(reap_hook);
    le_set_wakeup_fd(wakeup_pipe[0]);

    for (;;) {
        jobs_reap();
        jobs_notify();
        if (sh.stopped_jobs_warned > 0)
            sh.stopped_jobs_warned--; /* the warning lasts one command */

        char *prompt = build_prompt(use_editor);
        int intr;
        char *line = read_interactive(prompt, &intr);
        free(prompt);
        if (!line) { /* Ctrl-D */
            if (jobs_any_stopped() && !sh.stopped_jobs_warned) {
                fputs("\nThere are stopped jobs.\n", stderr);
                sh.stopped_jobs_warned = 2;
                continue;
            }
            fputs("exit\n", stderr);
            break;
        }
        if (intr) {
            sh.last_status = 130;
            free(line);
            continue;
        }

        /* Keep reading while the command is incomplete. */
        StrBuf acc;
        sb_init(&acc);
        sb_puts(&acc, line);
        free(line);
        int aborted = 0;
        while (!line_is_complete(acc.data)) {
            char *more = read_interactive("> ", &intr);
            if (!more)
                break; /* run_line will report the syntax error */
            if (intr) {
                free(more);
                aborted = 1;
                break;
            }
            sb_putc(&acc, '\n');
            sb_puts(&acc, more);
            free(more);
        }
        if (aborted) {
            sh.last_status = 130;
            sb_free(&acc);
            continue;
        }

        char *expanded = NULL;
        int hx = history_expand(acc.data, &expanded);
        if (hx < 0) {
            sh.last_status = 1;
            sb_free(&acc);
            continue;
        }
        const char *cmd = hx ? expanded : acc.data;
        if (hx)
            fprintf(stderr, "%s\n", cmd); /* show what will run, like bash */
        history_add(cmd);
        run_line(cmd);
        free(expanded);
        sb_free(&acc);
        if (sh.exit_requested)
            break;
    }
}

/* ---------- startup ---------- */

static void usage(FILE *f) {
    fprintf(f, "usage: " SHELL_NAME " [-c command [name [args...]] | script [args...]]\n"
               "       " SHELL_NAME " --version | --help\n");
}

static char *find_self(const char *argv0) {
    char buf[PATH_MAX];
    if (realpath("/proc/self/exe", buf))
        return xstrdup(buf);
    if (strchr(argv0, '/') && realpath(argv0, buf))
        return xstrdup(buf);
    char *p = find_in_path(argv0);
    if (p && realpath(p, buf)) {
        free(p);
        return xstrdup(buf);
    }
    free(p);
    return NULL;
}

static void init_environment(void) {
    const char *lvl = getenv("SHLVL");
    char buf[32];
    snprintf(buf, sizeof buf, "%d", (lvl ? atoi(lvl) : 0) + 1);
    setenv("SHLVL", buf, 1);
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof cwd))
        setenv("PWD", cwd, 1);
}

int main(int argc, char **argv) {
    memset(&sh, 0, sizeof sh);
    sh.tty_fd = -1;
    sh.self_path = find_self(argv[0]);

    const char *command = NULL;
    const char *script = NULL;
    int argi = 1;
    if (argc > 1) {
        if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(argv[1], "--version") == 0) {
            printf(SHELL_NAME " " MYSHELL_VERSION "\n");
            return 0;
        }
        if (strcmp(argv[1], "-c") == 0) {
            if (argc < 3) {
                ERR("-c: option requires an argument\n");
                usage(stderr);
                return 2;
            }
            command = argv[2];
            argi = 3;
        } else if (argv[1][0] == '-' && argv[1][1] != '\0') {
            ERR("%s: invalid option\n", argv[1]);
            usage(stderr);
            return 2;
        } else {
            script = argv[1];
            argi = 2;
        }
    }

    /* Positional parameters: $0 $1 ... */
    static char *default_args[] = {SHELL_NAME, NULL};
    if (command) {
        /* myshell -c 'cmd' [name [args...]]: name becomes $0. */
        if (argi < argc) {
            sh.pos_args = argv + argi;
            sh.npos_args = argc - argi;
        } else {
            sh.pos_args = default_args;
            sh.npos_args = 1;
        }
    } else if (script) {
        sh.pos_args = argv + 1;
        sh.npos_args = argc - 1;
    } else {
        sh.pos_args = argv;
        sh.npos_args = 1;
    }

    init_environment();
    init_signals();

    if (command) {
        run_string(command);
    } else if (script) {
        int fd = open(script, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            ERR("%s: %s\n", script, strerror(errno));
            return errno == ENOENT ? 127 : 126;
        }
        int high = fcntl(fd, F_DUPFD_CLOEXEC, 10); /* keep 0-9 for users */
        if (high >= 0) {
            close(fd);
            fd = high;
        }
        run_fd(fd);
        close(fd);
    } else if (isatty(STDIN_FILENO) && isatty(STDERR_FILENO)) {
        sh.interactive = 1;
        init_job_control();
        char *hist = history_path();
        if (hist)
            history_load(hist);
        source_rc();
        if (!sh.exit_requested)
            interactive_loop();
        if (hist) {
            history_save(hist);
            free(hist);
        }
        jobs_hangup_all();
    } else {
        run_fd(STDIN_FILENO);
    }

    int code = sh.exit_requested ? sh.exit_code : sh.last_status;
    fflush(stdout);
    history_clear();
    aliases_free();
    vars_free();
    jobs_clear_all();
    free(sh.self_path);
    return code;
}
