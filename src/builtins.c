/* builtins.c - commands that must (or should) run in the shell process. */
#include "builtins.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "exec.h"
#include "history.h"
#include "jobs.h"
#include "shell.h"
#include "util.h"
#include "vars.h"

extern char **environ;

#define ERR(...) fprintf(stderr, SHELL_NAME ": " __VA_ARGS__)

/* ---------- aliases ---------- */

typedef struct Alias {
    char *name;
    char *value;
    struct Alias *next;
} Alias;

static Alias *aliases;

const char *alias_get(const char *name) {
    for (Alias *a = aliases; a; a = a->next)
        if (strcmp(a->name, name) == 0)
            return a->value;
    return NULL;
}

const char *alias_name_at(int i) {
    for (Alias *a = aliases; a; a = a->next, i--)
        if (i == 0)
            return a->name;
    return NULL;
}

static void alias_set(const char *name, const char *value) {
    Alias **pp = &aliases;
    while (*pp && strcmp((*pp)->name, name) != 0)
        pp = &(*pp)->next;
    if (*pp) {
        free((*pp)->value);
        (*pp)->value = xstrdup(value);
        return;
    }
    Alias *a = xmalloc(sizeof(Alias));
    a->name = xstrdup(name);
    a->value = xstrdup(value);
    a->next = NULL;
    *pp = a;
}

static int alias_remove(const char *name) {
    Alias **pp = &aliases;
    while (*pp && strcmp((*pp)->name, name) != 0)
        pp = &(*pp)->next;
    if (!*pp)
        return -1;
    Alias *a = *pp;
    *pp = a->next;
    free(a->name);
    free(a->value);
    free(a);
    return 0;
}

void aliases_free(void) {
    while (aliases)
        alias_remove(aliases->name);
}

static int valid_alias_name(const char *s, size_t n) {
    if (n == 0)
        return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || strchr("_-.:+,@%", c)))
            return 0;
    }
    return 1;
}

/* Prints a value in single quotes, escaping embedded single quotes. */
static void print_quoted(const char *v) {
    putchar('\'');
    for (; *v; v++) {
        if (*v == '\'')
            fputs("'\\''", stdout);
        else
            putchar(*v);
    }
    putchar('\'');
}

static int bi_alias(int argc, char **argv) {
    if (argc == 1) {
        for (Alias *a = aliases; a; a = a->next) {
            printf("alias %s=", a->name);
            print_quoted(a->value);
            putchar('\n');
        }
        return 0;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const char *eq = strchr(argv[i], '=');
        if (eq) {
            size_t n = (size_t)(eq - argv[i]);
            if (!valid_alias_name(argv[i], n)) {
                ERR("alias: `%.*s': invalid alias name\n", (int)n, argv[i]);
                status = 1;
                continue;
            }
            char *name = xstrndup(argv[i], n);
            alias_set(name, eq + 1);
            free(name);
        } else {
            const char *v = alias_get(argv[i]);
            if (!v) {
                ERR("alias: %s: not found\n", argv[i]);
                status = 1;
                continue;
            }
            printf("alias %s=", argv[i]);
            print_quoted(v);
            putchar('\n');
        }
    }
    return status;
}

static int bi_unalias(int argc, char **argv) {
    if (argc < 2) {
        ERR("unalias: usage: unalias [-a] name [name ...]\n");
        return 2;
    }
    if (strcmp(argv[1], "-a") == 0) {
        aliases_free();
        return 0;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        if (alias_remove(argv[i]) < 0) {
            ERR("unalias: %s: not found\n", argv[i]);
            status = 1;
        }
    }
    return status;
}

/* ---------- directory builtins ---------- */

static int bi_cd(int argc, char **argv) {
    const char *target;
    int print_dir = 0;
    if (argc > 2) {
        ERR("cd: too many arguments\n");
        return 1;
    }
    if (argc == 1) {
        target = var_get("HOME");
        if (!target || !*target) {
            ERR("cd: HOME not set\n");
            return 1;
        }
    } else if (strcmp(argv[1], "-") == 0) {
        target = var_get("OLDPWD");
        if (!target || !*target) {
            ERR("cd: OLDPWD not set\n");
            return 1;
        }
        print_dir = 1;
    } else {
        target = argv[1];
    }

    char oldcwd[PATH_MAX];
    if (!getcwd(oldcwd, sizeof oldcwd)) {
        const char *pwd = var_get("PWD");
        snprintf(oldcwd, sizeof oldcwd, "%s", pwd ? pwd : "");
    }
    /* target may point into the environment, which setenv can change. */
    char *dest = xstrdup(target);
    if (chdir(dest) < 0) {
        ERR("cd: %s: %s\n", dest, strerror(errno));
        free(dest);
        return 1;
    }
    free(dest);
    char newcwd[PATH_MAX];
    if (getcwd(newcwd, sizeof newcwd)) {
        setenv("OLDPWD", oldcwd, 1);
        setenv("PWD", newcwd, 1);
        if (print_dir)
            printf("%s\n", newcwd);
    }
    return 0;
}

static int bi_pwd(int argc, char **argv) {
    (void)argc;
    (void)argv;
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof buf)) {
        ERR("pwd: %s\n", strerror(errno));
        return 1;
    }
    printf("%s\n", buf);
    return 0;
}

/* ---------- shell state builtins ---------- */

static int bi_exit(int argc, char **argv) {
    if (argc > 2) {
        ERR("exit: too many arguments\n");
        return 1;
    }
    int code = sh.last_status;
    if (argc == 2) {
        char *end;
        errno = 0;
        long v = strtol(argv[1], &end, 10);
        if (*argv[1] == '\0' || *end != '\0' || errno) {
            ERR("exit: %s: numeric argument required\n", argv[1]);
            code = 2;
        } else {
            code = (int)(v & 0xff);
        }
    }
    if (sh.interactive && jobs_any_stopped() && !sh.stopped_jobs_warned) {
        fprintf(stderr, "There are stopped jobs.\n");
        sh.stopped_jobs_warned = 2;
        return 1;
    }
    sh.exit_requested = 1;
    sh.exit_code = code;
    return code;
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int bi_export(int argc, char **argv) {
    if (argc == 1 || (argc == 2 && strcmp(argv[1], "-p") == 0)) {
        size_t n = 0;
        while (environ[n])
            n++;
        char **sorted = xmalloc((n + 1) * sizeof(char *));
        memcpy(sorted, environ, n * sizeof(char *));
        qsort(sorted, n, sizeof(char *), cmp_str);
        for (size_t i = 0; i < n; i++) {
            const char *eq = strchr(sorted[i], '=');
            if (!eq)
                continue;
            printf("export %.*s=", (int)(eq - sorted[i]), sorted[i]);
            print_quoted(eq + 1);
            putchar('\n');
        }
        free(sorted);
        return 0;
    }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const char *eq = strchr(argv[i], '=');
        size_t n = eq ? (size_t)(eq - argv[i]) : strlen(argv[i]);
        if (!is_identifier_n(argv[i], n)) {
            ERR("export: `%s': not a valid identifier\n", argv[i]);
            status = 1;
            continue;
        }
        char *name = xstrndup(argv[i], n);
        var_export(name, eq ? eq + 1 : NULL);
        free(name);
    }
    return status;
}

static int bi_unset(int argc, char **argv) {
    int status = 0;
    for (int i = 1; i < argc; i++) {
        if (!is_identifier(argv[i])) {
            ERR("unset: `%s': not a valid identifier\n", argv[i]);
            status = 1;
            continue;
        }
        var_unset(argv[i]);
    }
    return status;
}

static int bi_history(int argc, char **argv) {
    int n = history_len();
    int from = 0;
    if (argc >= 2) {
        if (strcmp(argv[1], "-c") == 0) {
            history_clear();
            return 0;
        }
        char *end;
        long k = strtol(argv[1], &end, 10);
        if (*end != '\0' || k < 0) {
            ERR("history: %s: numeric argument required\n", argv[1]);
            return 1;
        }
        if (k < n)
            from = n - (int)k;
    }
    for (int i = from; i < n; i++)
        printf("%5d  %s\n", history_base() + i, history_get(i));
    return 0;
}

static int bi_source(int argc, char **argv) {
    if (argc < 2) {
        ERR("%s: filename argument required\n", argv[0]);
        return 2;
    }
    int fd = open(argv[1], O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        ERR("%s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    int st = run_fd(fd);
    close(fd);
    return st;
}

/* ---------- job control builtins ---------- */

static int bi_jobs(int argc, char **argv) {
    int longfmt = 0;
    int first = 1;
    if (argc > 1 && strcmp(argv[1], "-l") == 0) {
        longfmt = 1;
        first = 2;
    }
    jobs_reap();
    int status = 0;
    for (Job *j = jobs_first(); j; j = j->next) {
        int listed = (first >= argc);
        for (int i = first; i < argc && !listed; i++)
            if (job_find(argv[i]) == j)
                listed = 1;
        if (!listed)
            continue;
        char buf[64];
        const char *state = job_state_string(j, buf, sizeof buf);
        int running = !job_is_completed(j) && !job_is_stopped(j);
        if (longfmt)
            printf("[%d]%c %d %-24s%s%s\n", j->id, job_mark(j),
                   (int)j->pgid, state, j->text, running ? " &" : "");
        else
            printf("[%d]%c  %-24s%s%s\n", j->id, job_mark(j), state,
                   j->text, running ? " &" : "");
    }
    for (int i = first; i < argc; i++) {
        if (!job_find(argv[i])) {
            ERR("jobs: %s: no such job\n", argv[i]);
            status = 1;
        }
    }
    /* Finished jobs are reported once, then forgotten. */
    Job *j = jobs_first();
    while (j) {
        Job *next = j->next;
        if (job_is_completed(j))
            job_remove(j);
        j = next;
    }
    return status;
}

static Job *find_job_arg(const char *who, int argc, char **argv) {
    Job *j = job_find(argc > 1 ? argv[1] : NULL);
    if (!j)
        ERR("%s: %s: no such job\n", who, argc > 1 ? argv[1] : "current");
    return j;
}

static int bi_fg(int argc, char **argv) {
    if (!sh.job_control) {
        ERR("fg: no job control\n");
        return 1;
    }
    jobs_reap();
    Job *j = find_job_arg("fg", argc, argv);
    if (!j)
        return 1;
    printf("%s\n", j->text);
    fflush(stdout);
    return job_foreground(j, 1);
}

static int bi_bg(int argc, char **argv) {
    if (!sh.job_control) {
        ERR("bg: no job control\n");
        return 1;
    }
    jobs_reap();
    Job *j = find_job_arg("bg", argc, argv);
    if (!j)
        return 1;
    if (!job_is_stopped(j)) {
        ERR("bg: job %d already in background\n", j->id);
        return 0;
    }
    job_background(j, 1);
    printf("[%d]%c %s &\n", j->id, job_mark(j), j->text);
    return 0;
}

static const struct {
    const char *name;
    int num;
} signames[] = {
    {"HUP", SIGHUP},   {"INT", SIGINT},     {"QUIT", SIGQUIT},
    {"ILL", SIGILL},   {"TRAP", SIGTRAP},   {"ABRT", SIGABRT},
    {"BUS", SIGBUS},   {"FPE", SIGFPE},     {"KILL", SIGKILL},
    {"USR1", SIGUSR1}, {"SEGV", SIGSEGV},   {"USR2", SIGUSR2},
    {"PIPE", SIGPIPE}, {"ALRM", SIGALRM},   {"TERM", SIGTERM},
    {"CHLD", SIGCHLD}, {"CONT", SIGCONT},   {"STOP", SIGSTOP},
    {"TSTP", SIGTSTP}, {"TTIN", SIGTTIN},   {"TTOU", SIGTTOU},
    {"URG", SIGURG},   {"XCPU", SIGXCPU},   {"XFSZ", SIGXFSZ},
    {"VTALRM", SIGVTALRM}, {"PROF", SIGPROF}, {"WINCH", SIGWINCH},
    {"SYS", SIGSYS},
};
#define NSIGNAMES (sizeof signames / sizeof signames[0])

static int parse_signal(const char *s) {
    if (isdigit((unsigned char)*s)) {
        char *end;
        long v = strtol(s, &end, 10);
        return (*end == '\0' && v >= 0 && v < 65) ? (int)v : -1;
    }
    if (strncasecmp(s, "SIG", 3) == 0)
        s += 3;
    for (size_t i = 0; i < NSIGNAMES; i++)
        if (strcasecmp(s, signames[i].name) == 0)
            return signames[i].num;
    return -1;
}

static int bi_kill(int argc, char **argv) {
    int sig = SIGTERM;
    int i = 1;
    if (argc < 2) {
        ERR("kill: usage: kill [-s sigspec | -signum] pid | %%job ... or kill -l\n");
        return 2;
    }
    if (strcmp(argv[1], "-l") == 0) {
        for (size_t k = 0; k < NSIGNAMES; k++)
            printf("%2d) SIG%s\n", signames[k].num, signames[k].name);
        return 0;
    }
    if (strcmp(argv[1], "-s") == 0) {
        if (argc < 3 || (sig = parse_signal(argv[2])) < 0) {
            ERR("kill: %s: invalid signal specification\n",
                argc < 3 ? "" : argv[2]);
            return 1;
        }
        i = 3;
    } else if (argv[1][0] == '-' && argv[1][1]) {
        if ((sig = parse_signal(argv[1] + 1)) < 0) {
            ERR("kill: %s: invalid signal specification\n", argv[1] + 1);
            return 1;
        }
        i = 2;
    }
    if (i >= argc) {
        ERR("kill: usage: kill [-s sigspec | -signum] pid | %%job ...\n");
        return 2;
    }
    int status = 0;
    for (; i < argc; i++) {
        if (argv[i][0] == '%') {
            Job *j = job_find(argv[i]);
            if (!j) {
                ERR("kill: %s: no such job\n", argv[i]);
                status = 1;
                continue;
            }
            if (job_signal(j, sig) < 0) {
                ERR("kill: %s: %s\n", argv[i], strerror(errno));
                status = 1;
                continue;
            }
            /* A stopped job must be continued to act on the signal. */
            if (sig != SIGKILL && sig != SIGCONT && job_is_stopped(j))
                job_signal(j, SIGCONT);
        } else {
            char *end;
            long pid = strtol(argv[i], &end, 10);
            if (*argv[i] == '\0' || *end != '\0') {
                ERR("kill: %s: arguments must be process or job IDs\n",
                    argv[i]);
                status = 1;
                continue;
            }
            if (kill((pid_t)pid, sig) < 0) {
                ERR("kill: (%ld) - %s\n", pid, strerror(errno));
                status = 1;
            }
        }
    }
    return status;
}

static int bi_wait(int argc, char **argv) {
    int status = 0;
    if (argc == 1) {
        Job *j = jobs_first();
        while (j) {
            Job *next = j->next;
            if (j->background) {
                job_wait(j);
                if (job_is_completed(j))
                    job_remove(j);
            }
            j = next;
        }
        return 0;
    }
    for (int i = 1; i < argc; i++) {
        Job *j = NULL;
        if (argv[i][0] == '%') {
            j = job_find(argv[i]);
        } else {
            long pid = strtol(argv[i], NULL, 10);
            for (Job *k = jobs_first(); k && !j; k = k->next)
                for (int p = 0; p < k->nprocs; p++)
                    if (k->procs[p].pid == pid)
                        j = k;
        }
        if (!j) {
            ERR("wait: %s: no such job or not a child of this shell\n", argv[i]);
            status = 127;
            continue;
        }
        job_wait(j);
        status = job_exit_status(j);
        if (job_is_completed(j))
            job_remove(j);
    }
    return status;
}

/* ---------- introspection ---------- */

static int bi_type(int argc, char **argv) {
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = alias_get(argv[i]);
        if (a) {
            printf("%s is aliased to `%s'\n", argv[i], a);
        } else if (is_builtin(argv[i])) {
            printf("%s is a shell builtin\n", argv[i]);
        } else {
            char *path = find_in_path(argv[i]);
            if (path) {
                printf("%s is %s\n", argv[i], path);
                free(path);
            } else {
                ERR("type: %s: not found\n", argv[i]);
                status = 1;
            }
        }
    }
    return status;
}

static int bi_help(int argc, char **argv);

typedef int (*BuiltinFn)(int, char **);

static const struct {
    const char *name;
    BuiltinFn fn;
    const char *usage;
} builtins[] = {
    {"cd", bi_cd, "cd [dir | -]       change directory (default $HOME)"},
    {"pwd", bi_pwd, "pwd                print the working directory"},
    {"exit", bi_exit, "exit [n]           leave the shell"},
    {"export", bi_export, "export [K[=V] ...] export variables to child processes"},
    {"unset", bi_unset, "unset NAME ...     remove variables"},
    {"history", bi_history, "history [n | -c]   show or clear command history"},
    {"jobs", bi_jobs, "jobs [-l] [%n]     list background and stopped jobs"},
    {"fg", bi_fg, "fg [%n]            resume a job in the foreground"},
    {"bg", bi_bg, "bg [%n]            resume a stopped job in the background"},
    {"kill", bi_kill, "kill [-SIG] pid|%n send a signal to a process or job"},
    {"wait", bi_wait, "wait [pid|%n ...]  wait for background jobs"},
    {"alias", bi_alias, "alias [k=v ...]    define or list aliases"},
    {"unalias", bi_unalias, "unalias [-a] k ... remove aliases"},
    {"type", bi_type, "type name ...      describe how a name would be run"},
    {"source", bi_source, "source file        run commands from a file"},
    {".", bi_source, ". file             same as source"},
    {"help", bi_help, "help               show this list"},
};
#define NBUILTINS (sizeof builtins / sizeof builtins[0])

static int bi_help(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf("%s builtins:\n", SHELL_NAME);
    for (size_t i = 0; i < NBUILTINS; i++)
        printf("  %s\n", builtins[i].usage);
    printf("\nOperators: | > >> < 2> 2>&1 &> && || ; &   Expansion: $VAR ${VAR} $? $$ $! ~ * ? [..]\n");
    return 0;
}

int is_builtin(const char *name) {
    for (size_t i = 0; i < NBUILTINS; i++)
        if (strcmp(builtins[i].name, name) == 0)
            return 1;
    return 0;
}

int run_builtin(int argc, char **argv) {
    for (size_t i = 0; i < NBUILTINS; i++)
        if (strcmp(builtins[i].name, argv[0]) == 0)
            return builtins[i].fn(argc, argv);
    return 127;
}

const char *builtin_name_at(int i) {
    return (i >= 0 && (size_t)i < NBUILTINS) ? builtins[i].name : NULL;
}

int builtin_takes_assignments(const char *name) {
    return strcmp(name, "export") == 0 || strcmp(name, "alias") == 0;
}
