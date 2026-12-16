#!/usr/bin/env python3
"""Interactive tests for myshell, driven through a real pseudo-terminal.

These cover what can't be tested with `-c`: the line editor, Ctrl+C,
Ctrl+Z / fg / bg job control, history recall, Tab completion, and reaping
of background children while the shell sits idle at the prompt.

usage: python3 tests/test_interactive.py ./myshell
"""
import fcntl
import os
import pty
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time

ANSI = re.compile(rb"\x1b\[[0-9;]*[A-Za-z]")


class Shell:
    def __init__(self, binary, home):
        self.home = home
        pid, fd = pty.fork()
        if pid == 0:
            os.chdir(home)
            env = {
                "PATH": "/usr/local/bin:/usr/bin:/bin",
                "HOME": home,
                "TERM": "xterm",
            }
            os.execve(binary, [binary], env)
        self.pid, self.fd = pid, fd
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 200, 0, 0))
        self.buf = b""
        self.expect(rb"\$ ")

    def read(self, timeout):
        end = time.time() + timeout
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], max(0, end - time.time()))
            if not r:
                break
            try:
                data = os.read(self.fd, 4096)
            except OSError:
                break
            if not data:
                break
            self.buf += data

    def expect(self, pattern, timeout=5):
        """Waits until `pattern` appears in the (ANSI-stripped) output and
        consumes the output up to the end of the match."""
        if isinstance(pattern, str):
            pattern = pattern.encode()
        end = time.time() + timeout
        while True:
            clean = ANSI.sub(b"", self.buf)
            m = re.search(pattern, clean)
            if m:
                # Drop everything through the match (in the cleaned stream).
                self.buf = clean[m.end():]
                return m
            if time.time() > end:
                raise AssertionError(
                    "timed out waiting for %r; output so far: %r" % (pattern, clean[-600:])
                )
            self.read(0.1)

    def send(self, data):
        if isinstance(data, str):
            data = data.encode()
        os.write(self.fd, data)

    def line(self, text):
        self.send(text + "\r")

    def prompt(self):
        self.expect(rb"myshell:[^\r\n]*\$ ")

    def children_states(self):
        out = subprocess.run(
            ["ps", "-o", "stat=", "--ppid", str(self.pid)],
            capture_output=True, text=True,
        ).stdout
        return [s.strip() for s in out.splitlines() if s.strip()]

    def close(self):
        try:
            os.kill(self.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        try:
            os.waitpid(self.pid, 0)
        except ChildProcessError:
            pass
        os.close(self.fd)


TESTS = []


def test(fn):
    TESTS.append(fn)
    return fn


@test
def runs_a_command(sh):
    sh.line("echo hello-from-pty")
    sh.expect(r"\r\nhello-from-pty\r\n")
    sh.prompt()


@test
def ctrl_c_kills_child_not_shell(sh):
    sh.line("sleep 30")
    time.sleep(0.3)
    sh.send(b"\x03")
    sh.prompt()
    sh.line("echo status=$?")
    sh.expect(r"status=130")
    sh.prompt()


@test
def ctrl_c_at_prompt_clears_line(sh):
    sh.send("echo should-not-run")
    sh.send(b"\x03")
    sh.expect(r"\^C")
    sh.prompt()
    sh.line("echo after-ctrl-c")
    sh.expect(r"\r\nafter-ctrl-c\r\n")
    sh.prompt()


@test
def ctrl_c_aborts_rest_of_list(sh):
    sh.line("sleep 30; echo should-not-print")
    time.sleep(0.3)
    sh.send(b"\x03")
    sh.prompt()
    sh.line("echo next")
    sh.expect(r"\r\nnext\r\n")
    assert b"should-not-print" not in sh.buf


@test
def ctrl_z_then_jobs_bg_fg(sh):
    sh.line("sleep 30")
    time.sleep(0.3)
    sh.send(b"\x1a")  # Ctrl+Z
    sh.expect(r"\[1\]\+\s+Stopped\s+sleep 30")
    sh.prompt()
    sh.line("jobs")
    sh.expect(r"\[1\]\+\s+Stopped\s+sleep 30")
    sh.prompt()
    sh.line("bg")
    sh.expect(r"\[1\]\+ sleep 30 &")
    sh.prompt()
    sh.line("jobs")
    sh.expect(r"\[1\]\+\s+Running\s+sleep 30 &")
    sh.prompt()
    sh.line("fg %1")
    sh.expect(r"\r\nsleep 30\r\n")
    time.sleep(0.3)
    sh.send(b"\x03")  # the resumed job must own the terminal
    sh.prompt()
    sh.line("jobs; echo jobs-done")
    sh.expect(r"\r\njobs-done\r\n")
    sh.prompt()


@test
def stopped_job_survives_and_kill_works(sh):
    sh.line("sleep 30")
    time.sleep(0.3)
    sh.send(b"\x1a")
    sh.expect(r"Stopped")
    sh.prompt()
    sh.line("kill %1")
    sh.prompt()
    time.sleep(0.3)
    sh.line("")  # next prompt reports the finished job
    sh.expect(r"\[1\]\+\s+Terminated\s+sleep 30")


@test
def background_job_done_notice(sh):
    sh.line("sleep 0.2 &")
    sh.expect(r"\[1\] \d+")
    sh.prompt()
    time.sleep(0.6)
    sh.line("")
    sh.expect(r"\[1\]\+\s+Done\s+sleep 0\.2")
    sh.prompt()


@test
def background_children_reaped_while_idle(sh):
    sh.line("sleep 0.2 & sleep 0.2 &")
    sh.prompt()
    time.sleep(1.0)  # no keystrokes: only SIGCHLD can wake the shell
    states = sh.children_states()
    assert not any(s.startswith("Z") for s in states), "zombies: %r" % states


@test
def up_arrow_recalls_history(sh):
    sh.line("echo first-entry")
    sh.prompt()
    sh.line("echo second-entry")
    sh.prompt()
    sh.send(b"\x1b[A\x1b[A\r")  # Up, Up, Enter
    sh.expect(r"\r\nfirst-entry\r\n")
    sh.prompt()
    sh.send(b"\x1b[A\x1b[A\x1b[B\r")  # Up, Up, Down, Enter -> most recent but one
    sh.expect(r"\r\nfirst-entry\r\n")
    sh.prompt()


@test
def cursor_editing(sh):
    sh.send("echo abc")
    sh.send(b"\x1b[D\x1b[D")  # Left, Left
    sh.send("X\r")
    sh.expect(r"\r\naXbc\r\n")
    sh.prompt()
    sh.send("echo world")
    sh.send(b"\x01")  # Ctrl+A
    sh.send(b"\x1b[3~\x1b[3~\x1b[3~\x1b[3~")  # Delete x4 removes "echo"
    sh.send("printf '%s\\n'\r")
    sh.expect(r"\r\nworld\r\n")
    sh.prompt()
    sh.send("echo junk")
    sh.send(b"\x15")  # Ctrl+U kills the line
    sh.send("echo clean\r")
    sh.expect(r"\r\nclean\r\n")
    sh.prompt()


@test
def tab_completes_files(sh):
    with open(os.path.join(sh.home, "uniquefile_for_tab.txt"), "w") as f:
        f.write("tab-content\n")
    sh.send("cat uniquefile_fo\t\r")
    sh.expect(r"\r\ntab-content\r\n")
    sh.prompt()


@test
def tab_completes_commands(sh):
    sh.send("histo\t\r")
    sh.expect(r"\d+  history")  # "histo<Tab>" became "history "
    sh.prompt()


@test
def tab_lists_ambiguous(sh):
    os.mkdir(os.path.join(sh.home, "ambdir"))
    for name in ("alpha_one", "alpha_two"):
        open(os.path.join(sh.home, "ambdir", name), "w").close()
    sh.send("ls ambdir/al\t")
    time.sleep(0.2)
    sh.send("\t")
    sh.expect(r"alpha_one\s+alpha_two")
    sh.send(b"\x15\r")
    sh.prompt()


@test
def history_builtin(sh):
    sh.line("echo for-history")
    sh.prompt()
    sh.line("history 2")
    sh.expect(r"\d+  echo for-history\r\n\s+\d+  history 2")
    sh.prompt()


@test
def bang_bang(sh):
    sh.line("echo repeat-me")
    sh.prompt()
    sh.line("!!")
    sh.expect(r"echo repeat-me\r\nrepeat-me")
    sh.prompt()


@test
def continuation_prompt(sh):
    sh.line('echo "open')
    sh.expect(r"> ")
    sh.line('close"')
    sh.expect(r"open\r\nclose")
    sh.prompt()


@test
def cd_changes_prompt(sh):
    sh.line("cd /tmp")
    sh.expect(r"myshell:/tmp\$ ")
    sh.line("cd")
    sh.expect(r"myshell:~\$ ")


@test
def interactive_program_gets_terminal(sh):
    # A foreground child must be able to read from the terminal.
    sh.line("head -n 1")
    time.sleep(0.2)
    sh.line("typed-into-child")
    sh.expect(r"typed-into-child\r\ntyped-into-child")
    sh.prompt()


@test
def ctrl_d_exits(sh):
    sh.send(b"\x04")
    sh.expect(r"exit")
    _, status = os.waitpid(sh.pid, 0)
    assert os.WIFEXITED(status), status
    sh.pid = -1


@test
def exit_warns_about_stopped_jobs(sh):
    sh.line("sleep 30")
    time.sleep(0.3)
    sh.send(b"\x1a")
    sh.expect(r"Stopped")
    sh.prompt()
    sh.line("exit")
    sh.expect(r"There are stopped jobs\.")
    sh.prompt()
    sh.line("exit")
    _, status = os.waitpid(sh.pid, 0)
    assert os.WIFEXITED(status), status
    sh.pid = -1


def main():
    binary = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./myshell")
    if not shutil.which("ps"):
        print("ps not available; skipping interactive tests")
        return 0
    passed = failed = 0
    for fn in TESTS:
        home = tempfile.mkdtemp()
        sh = None
        try:
            sh = Shell(binary, home)
            fn(sh)
            passed += 1
            print("ok   %s" % fn.__name__)
        except Exception as e:  # noqa: BLE001 - report every failure
            failed += 1
            print("FAIL %s: %s" % (fn.__name__, e))
        finally:
            if sh and sh.pid > 0:
                sh.close()
            elif sh:
                os.close(sh.fd)
            shutil.rmtree(home, ignore_errors=True)
    print("\npassed: %d  failed: %d" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
