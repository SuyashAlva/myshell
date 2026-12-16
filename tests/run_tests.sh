#!/usr/bin/env bash
# Integration tests for myshell. Each case runs a script through the shell
# (via -c) and compares stdout, and optionally stderr and the exit status.
#
#   usage: tests/run_tests.sh ./myshell
set -u

SH="$(cd "$(dirname "${1:-./myshell}")" && pwd)/$(basename "${1:-./myshell}")"
if [ ! -x "$SH" ]; then
    echo "shell binary not found: $SH" >&2
    exit 2
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
cd "$WORK" || exit 2

pass=0
fail=0

# check NAME SCRIPT EXPECTED_STDOUT [EXPECTED_STATUS]
check() {
    local name="$1" script="$2" expected="$3" want_status="${4:-0}"
    local actual status
    actual="$(cd "$WORK" && "$SH" -c "$script" 2>/dev/null)"
    status=$?
    if [ "$actual" == "$expected" ] && [ "$status" -eq "$want_status" ]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        printf 'FAIL: %s\n  script:   %s\n  expected: %q (status %s)\n  actual:   %q (status %s)\n' \
            "$name" "$script" "$expected" "$want_status" "$actual" "$status"
    fi
}

# check_err NAME SCRIPT EXPECTED_STDERR_SUBSTRING [EXPECTED_STATUS]
check_err() {
    local name="$1" script="$2" needle="$3" want_status="${4:-}"
    local err status
    err="$(cd "$WORK" && "$SH" -c "$script" 2>&1 >/dev/null)"
    status=$?
    if [[ "$err" == *"$needle"* ]] && { [ -z "$want_status" ] || [ "$status" -eq "$want_status" ]; }; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        printf 'FAIL: %s\n  script:   %s\n  expected stderr containing: %s (status %s)\n  actual:   %q (status %s)\n' \
            "$name" "$script" "$needle" "${want_status:-any}" "$err" "$status"
    fi
}

# check_stdin NAME INPUT EXPECTED_STDOUT : feeds a script on stdin
check_stdin() {
    local name="$1" input="$2" expected="$3"
    local actual
    actual="$(cd "$WORK" && printf '%s' "$input" | "$SH" 2>/dev/null)"
    if [ "$actual" == "$expected" ]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        printf 'FAIL: %s\n  input:    %q\n  expected: %q\n  actual:   %q\n' \
            "$name" "$input" "$expected" "$actual"
    fi
}

echo "== Phase 1: REPL, parsing, builtins, PATH =="
check "simple command"        'echo hello world'              'hello world'
check "extra whitespace"      '   echo    a     b   '         'a b'
check "single quotes"         "echo 'a   b' 'c\$HOME'"        'a   b c$HOME'
check "double quotes"         'echo "a   b"'                  'a   b'
check "escaped space"         'echo a\ \ b'                   'a  b'
check "escaped quote in dq"   'echo "say \"hi\""'             'say "hi"'
check "adjacent quoting"      "echo 'a'\"b\"c"                'abc'
check "empty string arg"      'printf "[%s]\n" "" x'          $'[]\n[x]'
check "comment"               'echo yes # no'                 'yes'
check "hash inside word"      'echo a#b'                      'a#b'
check "pwd builtin"           'cd / && pwd'                   '/'
check "cd updates PWD"        'cd /tmp && echo $PWD'          '/tmp'
check "cd - returns"          'cd / && cd /tmp && cd - >/dev/null && pwd' '/'
check "cd no args goes HOME"  'HOME=/tmp; cd; pwd'            '/tmp'
check_err "cd missing dir"    'cd /no/such/dir'               'cd: /no/such/dir: No such file or directory' 1
check "exit status"           'exit 3'                        ''  3
check "exit default status"   'false; exit'                   ''  1
check "exit stops the list"   'echo a; exit 0; echo b'        'a'
check "exit wraps to 8 bits"  'exit 257'                      ''  1
check_err "exit non-numeric"  'exit abc'                      'numeric argument required' 2
check "PATH search"           'ls -d /'                       '/'
check "absolute path"         '/bin/echo abs'                 'abs'
check_err "command not found" 'nosuchcommand_xyz'             'nosuchcommand_xyz: command not found' 127
check_err "permission denied" 'touch noexec; ./noexec'        'Permission denied' 126
check_err "is a directory"    '/tmp'                          'Is a directory' 126
check_err "no such file path" './missing_prog'                'No such file or directory' 127
check "exit status \$?"       'false; echo $?; true; echo $?' $'1\n0'
check "PATH change applies"   'PATH=/nonexistent; ls 2>/dev/null; R=$?; PATH=/usr/bin:/bin; echo $R' '127'

echo "== Phase 2: redirection, pipes, variables =="
check "output redirect"       'echo hi > out.txt; cat out.txt'           'hi'
check "truncate redirect"     'echo one > t.txt; echo two > t.txt; cat t.txt' 'two'
check "append redirect"       'echo a > ap.txt; echo b >> ap.txt; cat ap.txt' $'a\nb'
check "input redirect"        'printf "x\ny\n" > in.txt; wc -l < in.txt' '2'
check "stderr redirect"       'ls /no/such 2> err.txt; test -s err.txt && echo has-err' 'has-err'
check "stderr append"         'ls /nope1 2>e2; ls /nope2 2>>e2; wc -l < e2' '2'
check "2>&1 into pipe"        'ls /no/such 2>&1 | grep -c "No such"'     '1'
check "&> both streams"       'sh -c "echo o; echo e >&2" &> both.txt; sort both.txt' $'e\no'
check "redirect order"        'sh -c "echo e >&2" 2>&1 >/dev/null'        'e'
check "redirect before cmd"   '> pre.txt echo first; cat pre.txt'        'first'
check "redirect only creates" '> empty.txt; test -f empty.txt && echo made' 'made'
check "fd close >&-"          'echo hidden >&-; echo $?'                 '1'
check_err "missing input file" 'cat < /no/such/file'                     'No such file or directory' 1
check_err "bad fd dup"        'echo x >&9'                               'Bad file descriptor' 1
check_err "ambiguous redirect" 'F="a b"; echo x > $F'                    'ambiguous redirect' 1
check "builtin redirect restored" 'pwd > p.txt; echo after; cat p.txt | wc -l' $'after\n1'
check "builtin 2> redirect"   'cd /no/where 2>/dev/null; echo $?'        '1'
check "two-stage pipe"        'printf "b\na\n" | sort'                   $'a\nb'
check "three-stage pipe"      'printf "error 1\nok\nerror 2\n" > log; cat log | grep error | wc -l' '2'
check "five-stage pipe"       'seq 1 100 | grep 1 | sort -n | tail -n 3 | head -n 1' '81'
check "pipe status = last"    'false | true; echo $?'                    '0'
check "pipe status last fails" 'true | false; echo $?'                   '1'
check "pipe no hang (big)"    'seq 1 200000 | tail -n 1'                 '200000'
check "pipe early close"      'yes | head -n 2'                          $'y\ny'
check "builtin in pipeline"   'pwd | cat'                                "$WORK"
check "cd in pipeline is child" 'cd / | true; pwd'                       "$WORK"
check "var expansion"         'X=hello; echo $X'                         'hello'
check "braced var"            'X=ab; echo ${X}cd'                        'abcd'
check "unset var is empty"    'echo "[$NOPE_UNSET_VAR]"'                 '[]'
check "var in double quotes"  'X="a  b"; echo "$X"'                      'a  b'
check "field splitting"       'X="a  b"; printf "<%s>" $X'               '<a><b>'
check "no split when quoted"  'X="a  b"; printf "<%s>" "$X"'             '<a  b>'
check "empty unquoted var vanishes" 'printf "<%s>" $NOPE x'              '<x>'
check "\$\$ is pid"           'test "$$" -gt 1 && echo ok'               'ok'
check "lone dollar"           'echo $ a$'                                '$ a$'
check "special in braces"     'false; echo ${?}'                         '1'
check_err "bad substitution"  'echo ${a b}'                              'bad substitution' 1
check "tilde"                 'HOME=/tmp; echo ~'                        '/tmp'
check "tilde slash"           'HOME=/tmp; echo ~/x'                      '/tmp/x'
check "quoted tilde"          'echo "~" '"'~'"                           '~ ~'
check "tilde user"            'echo ~root'                               "$(getent passwd root | cut -d: -f6)"
check "export to child"       'export FOO=bar; sh -c "echo \$FOO"'      'bar'
check "local not exported"    'FOO=bar; sh -c "echo [\$FOO]"'            '[]'
check "export existing local" 'FOO=bar; export FOO; sh -c "echo \$FOO"' 'bar'
check "export no split"       'V="1 2"; export X=$V; sh -c "echo \$X"'  '1 2'
check "prefix assignment"     'FOO=tmp sh -c "echo \$FOO"; echo "[$FOO]"' $'tmp\n[]'
check "unset"                 'export FOO=1; unset FOO; sh -c "echo [\$FOO]"' '[]'
check_err "export invalid"    'export 1x=2'                              'not a valid identifier' 1
check "export listing"        'export ZZ_TEST=v; export | grep ZZ_TEST'  "export ZZ_TEST='v'"
check "expansion at run time" 'export Y=1; echo $Y; Y=2; echo $Y'        $'1\n2'
check "assign then use"       'A=1 B=2; echo $A$B'                       '12'
check "SHLVL incremented"     'test "$SHLVL" -ge 1 && echo ok'           'ok'

echo "== Globbing =="
mkdir -p "$WORK/g" && touch "$WORK/g/a.c" "$WORK/g/b.c" "$WORK/g/c.h"
check "glob star"             'cd g && echo *.c'                         'a.c b.c'
check "glob question"         'cd g && echo ?.h'                         'c.h'
check "glob bracket"          'cd g && echo [ab].c'                      'a.c b.c'
check "no match stays literal" 'cd g && echo *.zzz'                      '*.zzz'
check "quoted glob literal"   'cd g && echo "*.c"'                       '*.c'
check "escaped glob literal"  'cd g && echo \*.c'                        '*.c'

echo "== Operators: ; && || =="
check "semicolon"             'echo a; echo b'                           $'a\nb'
check "and success"           'true && echo yes'                         'yes'
check "and failure"           'false && echo yes; echo $?'               '1'
check "or"                    'false || echo fallback'                   'fallback'
check "or short-circuit"      'true || echo no'                          ''
check "chain"                 'false && echo a || echo b'                'b'
check "chain 2"               'true && false || echo c && echo d'        $'c\nd'

echo "== Phase 3: jobs, history, aliases =="
check "background job runs"   'echo bg > bgout & wait; cat bgout'        'bg'
check "\$! set"               'sleep 0 & test -n "$!" && echo ok; wait'  'ok'
check "bg does not block"     'sleep 2 & echo immediate; kill %1'        'immediate'
check "wait returns status"   'sh -c "exit 7" & wait $!; echo $?' '7'
check "wait all"              'sh -c "sleep 0.2; echo one" & sh -c "echo two" & wait; echo done' "$(printf 'two\none\ndone')"
check "jobs lists running"    'sleep 5 & jobs; kill %1'                  '[1]+  Running                 sleep 5 &'
check "kill %job"             'sleep 5 & kill %1; wait %1; echo $?'      '143'
check "kill -9 %job"          'sleep 5 & kill -9 %1; wait %1; echo $?'   '137'
check "kill -s"               'sleep 5 & kill -s USR1 %1; wait %1; echo $?' '138'
check "background and-or"     'false && echo no || echo yes & wait'      'yes'
check "bg stdin is /dev/null" 'cat & wait; echo ok'                      'ok'
check_err "fg without job control" 'fg'                                  'no job control' 1
check "no zombies left"       'sleep 0.1 & sleep 0.1 & sleep 0.3; ps -o stat= --ppid $$ | grep -c Z' '0' 1
check "alias"                 "alias ll='echo listing'"$'\n''ll -x'    'listing -x'
check_stdin "alias via stdin" $'alias hi=\'echo hello\'\nhi there\n'  'hello there'
check_stdin "alias chain"     $'alias a1=a2\nalias a2=\'echo chained\'\na1\n' 'chained'
check_stdin "alias self-ref"  $'alias ls=\'ls -d\'\nls /\n'           '/'
check_stdin "alias loop safe" $'alias x=\'y\'\nalias y=\'x\'\nx 2>/dev/null; echo survived\n' 'survived'
check_stdin "alias listing"   $'alias g=\'git status\'\nalias\n'      "alias g='git status'"
check_stdin "unalias"         $'alias q=\'echo q\'\nunalias q\nq 2>/dev/null; echo $?\n' '127'
check "type builtin"          'type cd'                                  'cd is a shell builtin'
check "type external"         'type ls | grep -c "ls is /"'              '1'
check_err "type missing"      'type nosuchcmd_q'                         'not found' 1
check "help lists builtins"   'help | grep -c "^  cd"'                   '1'

echo "== Scripts, stdin, source =="
printf 'echo line1\necho "multi\nline"\nexit 4\necho never\n' > "$WORK/s.sh"
check "script file"           "$SH $WORK/s.sh"                           $'line1\nmulti\nline' 4
printf 'echo "$0 $1 $2 $#"\n' > "$WORK/args.sh"
check "script positional args" "$SH $WORK/args.sh a b"                  "$WORK/args.sh a b 2"
check "-c positional args"    "$SH -c 'echo \$0-\$1' zero one"          'zero-one'
printf 'echo no-shebang\n' > "$WORK/ns.sh" && chmod +x "$WORK/ns.sh"
check "script without shebang" './ns.sh'                                'no-shebang'
printf 'SOURCED=yes\ncd /\n' > "$WORK/rc.sh"
check "source runs in shell"  "source $WORK/rc.sh; echo \$SOURCED; pwd"  $'yes\n/'
check "dot builtin"           ". $WORK/rc.sh; echo \$SOURCED"           'yes'
check_stdin "stdin script"    $'echo a\necho b\n'                     $'a\nb'
check_stdin "child reads rest of stdin" $'sh -c "read l; echo got \\$l"\nfrom-read\necho after\n' $'got from-read\nafter'
check_stdin "multiline quote stdin" $'echo "x\ny"\n'                  $'x\ny'
check_stdin "pipe continuation" $'echo cont |\n  tr a-z A-Z\n'        'CONT'
check_stdin "backslash continuation" $'echo a \\\nb\n'                'a b'
check_stdin "no trailing newline" 'echo last'                          'last'

echo "== Error handling =="
check_err "trailing pipe"     'echo a |'                                 "syntax error near unexpected token \`newline'" 2
check_err "leading pipe"      '| echo a'                                 "syntax error near unexpected token \`|'" 2
check_err "double pipe op"    'echo a | | echo b'                        "syntax error near unexpected token \`|'" 2
check_err "missing redir target" 'echo >'                                "syntax error near unexpected token \`newline'" 2
check_err "leading semicolon" '; echo'                                   "syntax error near unexpected token \`;'" 2
check_err "dangling and"      'echo a &&'                                "syntax error near unexpected token \`newline'" 2
check_err "unterminated quote" 'echo "abc'                               'unexpected end of input' 2
check_err "heredoc unsupported" 'cat <<EOF'                              'here-documents' 2
check_err "subshell unsupported" '(echo a)'                              'not supported' 2
check "shell survives errors" 'nosuch_cmd 2>/dev/null; echo still-here' 'still-here'
check "empty command"         ''                                         ''
check "only spaces"           '    '                                     ''

echo
echo "passed: $pass  failed: $fail"
[ "$fail" -eq 0 ]
