# myshell

A Unix shell written from scratch in C, built directly on POSIX system
calls: `fork`, `execv`, `waitpid`, `pipe`, `dup2`, `setpgid`, `tcsetpgrp`
and `sigaction`. It never hands a command line to `system()` or
`/bin/sh -c`. Tokenizing, parsing, expansion, process wiring and job
control all live in this repository.

```
myshell:~/projects$ cat server.log | grep -i error | sort | uniq -c > errors.txt
myshell:~/projects$ make -j8 2> build.err &
[1] 48213
myshell:~/projects$ sleep 100
^Z
[2]+  Stopped                 sleep 100
myshell:~/projects$ bg
[2]+ sleep 100 &
myshell:~/projects$ jobs
[1]-  Running                 make -j8 2> build.err &
[2]+  Running                 sleep 100 &
```

## Features

**Core**
- REPL with a prompt like `myshell:~/dir$ `, clean exit on `exit` or `Ctrl+D`
- Quoting: `'single'`, `"double"`, `\` escapes, adjacent quoting (`'a'"b"c`)
- Line continuation for unterminated quotes, trailing `\`, and trailing `|`, `&&` or `||`
- External commands resolved through `$PATH` (searched by the shell itself)
- Shebang-less scripts run with this shell, the way bash handles them

**I/O and processes**
- Redirection: `<`, `>`, `>>`, `2>`, `2>>`, `&>`, `&>>`, `2>&1`, `>&2`, `n>&-`, and any fd (`3>file`)
- Pipelines of any length (`a | b | c | d`), with every unused pipe end closed
- Lists: `;`, `&&`, `||`, and background `&` (including `a && b &`)

**Expansion**
- `$VAR`, `${VAR}`, `$?`, `$$`, `$!`, `$#`, `$0`–`$9`
- `~` and `~user`
- Field splitting of unquoted expansions
- Globbing: `*`, `?` and `[...]` (quoted metacharacters stay literal)

**Job control**
- Every pipeline runs in its own process group, and the terminal is handed to the foreground job
- `Ctrl+C` interrupts the foreground job, never the shell
- `Ctrl+Z` stops it; resume it with `fg` or `bg`
- `jobs`, `fg`, `bg`, `kill %n`, `wait`, plus `Done` and `Stopped` notifications
- Children are reaped promptly, even while the shell sits idle at the prompt, so no zombies

**Interactive editing**
- Raw-mode line editor: arrow keys, Home/End, `Ctrl+A/E/B/F/K/U/W/L`, Delete
- History browsing with Up/Down, saved to `~/.myshell_history`
- History expansion: `!!`, `!n`, `!-n`, `!prefix`
- Tab completion for commands (builtins, aliases, `$PATH`) and file paths; a second Tab lists the candidates

**Builtins**

`cd [dir|-]`, `pwd`, `exit [n]`, `export`, `unset`, `history [n|-c]`, `jobs [-l]`, `fg`,
`bg`, `kill`, `wait`, `alias`, `unalias`, `type`, `source` / `.`, `help`

**Startup file**
- `~/.myshellrc` is sourced by interactive shells, so aliases and exports can live there

## Build and run

You need a C11 compiler and `make` on Linux. macOS should work, but only Linux is tested in CI.

```bash
make
```

```bash
./myshell                        # interactive
```

```bash
./myshell script.sh arg1 arg2    # run a script
```

```bash
./myshell -c 'ls | wc -l'        # run a command string
```

## Tests

```bash
make test    # 141 integration tests + 20 pseudo-terminal tests
```

```bash
make asan    # the same suites under AddressSanitizer + UBSan
```

- `tests/run_tests.sh` covers parsing, quoting, expansion, globbing,
  redirections, pipelines, operators, builtins, background jobs, scripts and
  error handling.
- `tests/test_interactive.py` drives the shell through a real
  pseudo-terminal. It checks `Ctrl+C`, `Ctrl+Z`/`fg`/`bg`, arrow-key
  history, cursor editing, Tab completion, the continuation prompt, and that
  background children are reaped while the shell is idle.

## Architecture

| Module | Responsibility |
| :--- | :--- |
| `main.c` | Startup, signal setup, job-control init, the REPL, script and `-c` modes |
| `lineedit.c` | Raw-mode line editor (`termios`), history navigation |
| `complete.c` | Tab completion of commands and paths |
| `lexer.c` | State-machine tokenizer: words, quotes, operators, IO numbers |
| `parser.c` | Recursive-descent parser that builds the AST; alias expansion |
| `expand.c` | Tilde, variables, quote removal, field splitting, globbing |
| `exec.c` | `fork`/`execv`, pipes, `dup2` redirections, builtins in the parent |
| `jobs.c` | Job table, process groups, `waitpid` bookkeeping, notifications |
| `builtins.c` | Builtin commands and aliases |
| `history.c` | History list, persistence, `!` expansion |
| `vars.c` | Shell variables (local) versus the environment (exported) |

How a line flows through the shell:

```
read line -> lex (raw words + operators) -> alias expansion -> parse (AST)
          -> for each pipeline: expand words -> fork children -> setpgid
          -> dup2 pipes/redirections -> execv -> foreground: tcsetpgrp + waitpid
```

Words are expanded **at execution time**, not when the line is parsed, so
`export X=1; echo $X` sees the new value, as in a POSIX shell.

## Engineering notes

- **Pipe file descriptors.** For `a | b | c` the parent closes each pipe's
  write end right after forking the writer, and the read end right after
  forking the reader. A stray write end would leave the reader waiting
  forever for EOF. The test `seq 1 200000 | tail -n 1` guards against this.
- **Process groups and the terminal.** Each job gets its own process group,
  and the parent and the child both call `setpgid` to avoid a race. The
  foreground job receives the terminal through `tcsetpgrp`, so `Ctrl+C` and
  `Ctrl+Z` reach the job and not the shell. When the job finishes or stops,
  the shell takes the terminal back and restores its own `termios` modes.
- **Signals.** The interactive shell ignores `SIGINT`, `SIGQUIT`,
  `SIGTSTP`, `SIGTTIN`, `SIGTTOU` and `SIGTERM`. Ignored signals survive
  `exec`, so every child restores the dispositions the shell *inherited*
  before it calls `execv`.
- **No zombies.** The `SIGCHLD` handler only sets a flag and writes a byte
  to a self-pipe, which keeps it async-signal-safe. The line editor
  `poll()`s on both the terminal and that pipe. When a background child
  exits, the shell wakes up and reaps it with `waitpid(WNOHANG)`, even if
  nobody types anything.
- **Builtins with redirections** (`pwd > file`) run in the shell process.
  The shell first saves the affected fds with `F_DUPFD_CLOEXEC`, then
  applies the redirections, and restores the fds afterwards.
- **Reading stdin one byte at a time.** When commands come from a pipe
  (`… | myshell`), the shell reads unbuffered, so a child command can still
  read the input lines that follow it.
- **Error handling.** Unknown commands exit with 127, permission errors
  and directories with 126, and syntax errors with 2, using bash-style
  messages (``syntax error near unexpected token `|'``). The shell itself
  never crashes.

## Not supported (yet)

Here-documents (`<<`), command substitution (`$(...)`), arithmetic
(`$((...))`), subshells and `{ }` grouping, control flow (`if`, `for`,
`while`), functions, and `${VAR:-default}`-style parameter operators. The
lexer reports `<<` and `( )` as clear syntax errors instead of
misinterpreting them.
