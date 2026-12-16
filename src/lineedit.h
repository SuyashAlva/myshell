/* lineedit.h - a small raw-mode line editor (in the spirit of linenoise).
 *
 * Keys: Left/Right, Home/End, Ctrl-A/E/B/F, Up/Down and Ctrl-P/N (history),
 * Backspace, Delete, Ctrl-D, Ctrl-K, Ctrl-U, Ctrl-W, Ctrl-L, Ctrl-C, Tab.
 */
#ifndef MYSHELL_LINEEDIT_H
#define MYSHELL_LINEEDIT_H

/* Called whenever read() is interrupted by a signal (e.g. SIGCHLD), so
 * the shell can reap children while it sits at the prompt. */
void le_set_signal_hook(void (*hook)(void));

/* An fd that becomes readable when a signal needs servicing (self-pipe).
 * The editor polls it alongside stdin and calls the hook, then drains it. */
void le_set_wakeup_fd(int fd);

/* Returns 1 if stdin and stdout are terminals the editor can drive. */
int le_supported(void);

/* Reads a line. Returns an owned string, or NULL on EOF (Ctrl-D on an
 * empty line). After Ctrl-C it returns "" and le_interrupted() is 1. */
char *le_readline(const char *prompt);
int le_interrupted(void);

#endif
