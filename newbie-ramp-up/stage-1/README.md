# Stage 1 — `msh`: A Custom Linux Shell with Job Control & I/O Redirection

> Part of the virtualization ramp-up. This is the **systems-foundation**
> project: before you can reason about hypervisors and kernels, you must be
> fluent in how a process is born, how it talks to the kernel through file
> descriptors, and how a terminal shares itself between competing programs.

---

## 1. Objective

Build a working interactive shell in C — a "mini Bash" — that supports:

- **Command execution** via `fork()` + `execvp()`.
- **Pipelines** (`cat file | grep foo | wc -l`) built from `pipe()` + `dup2()`.
- **I/O redirection**: `< input`, `> output` (truncate), `>> output` (append).
- **Background execution** with `&`.
- **Job control**: `Ctrl-C` (SIGINT) and `Ctrl-Z` (SIGTSTP) affect the
  foreground job — not the shell — plus `jobs`, `fg`, and `bg` builtins.
- **Builtins** that must run inside the shell process: `cd`, `exit`, `help`.

The goal is not feature completeness (no quoting, globbing, or scripting).
The goal is to **internalize the Linux process/terminal API surface** that
every virtualization engineer relies on.

---

## 2. Why this matters for virtualization

A hypervisor is, at heart, a very fancy version of what a shell does:

| Shell concept                        | Virtualization analogue                         |
|--------------------------------------|-------------------------------------------------|
| `fork()` a child process             | Create a vCPU thread / guest context            |
| `execvp()` loads a new program image | Load a guest kernel image into guest memory     |
| File descriptors & `dup2()`          | Virtual device backends wired to host fds       |
| Pipes between processes              | virtio queues / shared-memory channels          |
| Signals & job control                | `VM_EXIT` handling, pause/resume of a guest      |
| Terminal ownership (`tcsetpgrp`)     | Console multiplexing between host and guest      |

If the `fork`/`exec`/`dup2`/signal model is second nature, the KVM work in
Stage 4 becomes "the same ideas, one layer down."

---

## 3. Architecture

```
                +-----------------------------------------------+
                |                 main() REPL                   |
                |  read line -> tokenize -> parse -> dispatch   |
                +-----------------------------------------------+
                       |                    |            |
                       v                    v            v
                 +-----------+       +--------------+  +-----------+
                 | tokenize  |       | parse_pipeline|  | builtins  |
                 | (lexer)   |       | (build cmd[]) |  | cd/exit.. |
                 +-----------+       +--------------+  +-----------+
                                            |
                                            v
                                   +------------------+
                                   |  run_pipeline    |
                                   |  fork/pipe/dup2  |
                                   |  execvp per stage|
                                   +------------------+
                                            |
                                            v
                                   +------------------+
                                   |  job table +     |
                                   |  signal handling |
                                   |  (SIGCHLD, tcset)|
                                   +------------------+
```

### Module responsibilities

- **REPL (`main`)** — the read-eval-print loop. Prints the prompt, reads a
  line, and drives the pipeline. Also drains child-state changes flagged by
  the SIGCHLD handler.
- **Tokenizer (`tokenize`)** — a tiny hand-written lexer. It splits input on
  whitespace and emits the operators `|  <  >  >>  &` as standalone tokens.
- **Parser (`parse_pipeline`)** — folds the token stream into an array of
  `command_t`, one per pipeline stage, attaching redirection filenames and
  detecting a trailing `&`.
- **Builtins (`run_builtin`)** — commands that must alter shell state
  (`cd`, `exit`) or inspect it (`jobs`, `fg`, `bg`, `help`). These cannot run
  in a forked child because a child's `chdir` would not affect the parent.
- **Executor (`run_pipeline`)** — the heart: creates pipes, forks a child per
  stage, wires `stdin`/`stdout` with `dup2`, applies redirection, and calls
  `execvp`. All stages share one **process group** so job control can signal
  them as a unit.
- **Job control (`init_shell`, `put_job_foreground`, `reap_children`,
  signal handlers)** — manages terminal ownership and the job table.

### Key data structures

```c
typedef struct {              // one pipeline stage
    char *argv[MSH_MAX_ARGS];
    int   argc;
    char *infile;             // "< file"  or NULL
    char *outfile;            // "> / >> file" or NULL
    int   append;             // 1 for >>
} command_t;

typedef struct {              // one job (pipeline) in the job table
    int         id;           // human-facing [1], [2], ...
    pid_t       pgid;         // process group = unit of job control
    job_state_t state;        // RUNNING / STOPPED / DONE
    char        cmdline[...]; // for `jobs` display
} job_t;
```

---

## 4. Important design decisions

1. **Process groups are the unit of job control, not individual PIDs.**
   Every command in a pipeline is placed into one process group whose ID is
   the first child's PID. `Ctrl-C` then sends `SIGINT` to *all* stages at once
   because the terminal delivers it to the foreground group `-pgid`.

2. **`setpgid` is called from both parent and child.** There is an inherent
   race: the child may `exec` before the parent sets its group, or vice-versa.
   Calling `setpgid(pid, pgid)` in *both* places makes the outcome
   deterministic regardless of scheduling. (This is the classic pattern from
   the GNU libc job-control example.)

3. **The shell ignores SIGINT/SIGTSTP/SIGTTOU; children restore defaults.**
   If the shell reacted to `Ctrl-C`, typing it would kill your shell. Instead
   the shell ignores those signals, and each child calls `signal(..., SIG_DFL)`
   right before `exec` so the *running program* responds normally.

4. **Terminal ownership is transferred with `tcsetpgrp`.** Only the foreground
   process group may read from the terminal. The shell hands the terminal to
   the job (`tcsetpgrp(term, pgid)`), waits, then takes it back. Forgetting
   this is the #1 cause of "my shell hangs / Ctrl-Z does nothing" bugs.

5. **SIGCHLD is handled asynchronously but reaped synchronously.** The signal
   handler only sets a `volatile sig_atomic_t` flag (the only async-signal-safe
   thing to do). Actual `waitpid` reaping happens at the top of the REPL loop,
   avoiding re-entrancy hazards with `printf`/`malloc`.

6. **Redirection is applied in the child, after pipe wiring.** A `>` on a
   pipeline stage overrides its pipe `stdout`, matching Bash semantics, and it
   only affects that one child because it happens post-`fork`.

7. **Builtins that mutate the shell run without forking.** `cd` in a child is a
   no-op for the parent, so single-command builtins are detected and executed
   directly in the shell process.

---

## 5. End-to-end walkthrough

Consider the user typing:

```
cat notes.txt | grep TODO > todos.txt &
```

1. **Read** — `fgets` pulls the line; a pristine copy is saved for the job
   table display.
2. **Tokenize** — produces:
   `["cat", "notes.txt", "|", "grep", "TODO", ">", "todos.txt", "&"]`.
3. **Parse** — builds two `command_t`s:
   - `cmd[0] = {argv:["cat","notes.txt"]}`
   - `cmd[1] = {argv:["grep","TODO"], outfile:"todos.txt"}`
   and sets `background = 1`.
4. **Execute (`run_pipeline`)**:
   - Create a pipe → `pipefd[0]`(read), `pipefd[1]`(write).
   - `fork` child #1 (`cat`): join new group (pgid = its pid), dup the pipe
     write end onto `stdout`, `execvp("cat", ...)`.
   - `fork` child #2 (`grep`): join the *same* group, dup the pipe read end
     onto `stdin`, then `apply_redirection` opens `todos.txt` and dups it onto
     `stdout` (overriding nothing here since grep is the last stage).
   - Parent closes its pipe fds so EOF propagates correctly.
5. **Because `&` is set**, the job is added to the table as RUNNING and the
   shell prints `[1] <pgid>` and immediately returns to the prompt — the
   terminal is *not* handed to the job.
6. **Later**, when both children exit, the kernel sends `SIGCHLD`. The handler
   sets `child_event`; on the next loop `reap_children` calls `waitpid`,
   prints `[1] Done ...`, and frees the job slot.

For a **foreground** job (no `&`), step 5 instead calls
`put_job_foreground`, which `tcsetpgrp`s the terminal to the job, `waitpid`s
until it exits or stops, then reclaims the terminal. Pressing `Ctrl-Z` stops
the job (SIGTSTP → the whole group), and the shell records it as STOPPED so
`fg`/`bg` can resume it.

---

## 6. How the modules interact

```
main ──reads line──► tokenize ──tokens──► parse_pipeline ──command_t[]──► run_pipeline
  ▲                                                                          │
  │                                                                          ├─ pipe()/fork()/dup2()/execvp()
  │                                                                          ├─ setpgid() → process group
  │                                                                          └─ job_add() → job table
  │
  └── reap_children ◄── SIGCHLD handler (sets child_event flag)
          │
          └── updates job table (RUNNING/STOPPED/DONE), prints notifications

put_job_foreground ── tcsetpgrp ──► terminal ownership ──► waitpid(WUNTRACED)
fg/bg builtins ──────► kill(-pgid, SIGCONT) ──► resume stopped groups
```

---

## 7. Build & run

> This is a WSL / bare-metal Linux program. It uses POSIX job-control APIs
> that exist on Linux but **not** on Windows natively.

```bash
cd newbie-ramp-up/stage-1
make            # produces ./msh   (needs gcc/clang: apt install build-essential)
./msh
```

Try it out:

```
msh:/home/you$ echo hello world
msh:/home/you$ ls | grep '\.c$'
msh:/home/you$ cat msh.c | wc -l
msh:/home/you$ sort < /etc/hostname > /tmp/out.txt
msh:/home/you$ sleep 30 &          # background job
msh:/home/you$ jobs                # list jobs
msh:/home/you$ sleep 100           # then press Ctrl-Z to stop it
msh:/home/you$ bg 1                # resume in background
msh:/home/you$ fg 1                # bring back to foreground
msh:/home/you$ help
msh:/home/you$ exit
```

For step-debugging: `make debug && gdb ./msh`.

---

## 8. How to build a shell like this from the ground up

Build incrementally; each step is independently testable. Do **not** try to
write job control first — it depends on everything else being solid.

**Step 1 — The REPL skeleton.**
Loop: print prompt → `fgets` a line → print it back. Handle EOF (`Ctrl-D`)
cleanly. This proves your I/O loop works.

**Step 2 — Tokenizer.**
Split a line into words on whitespace. Test with `printf`-style dumping of the
token array. Keep it dumb; add operator tokens (`| < > >> &`) only once plain
words work.

**Step 3 — Single command execution.**
`fork()`; in the child `execvp(argv[0], argv)`; in the parent `waitpid`.
Now `ls`, `echo`, `pwd` work. Handle `execvp` failure (print error, `_exit(127)`).

**Step 4 — Builtins.**
Add `exit` and `cd` *before* forking (they must affect the shell). Add `help`.
This teaches the crucial "why can't `cd` be a child?" lesson.

**Step 5 — I/O redirection.**
In the child, before `exec`, `open()` the file and `dup2()` it onto
`STDIN_FILENO`/`STDOUT_FILENO`. Implement `<`, `>`, then `>>` (add `O_APPEND`).

**Step 6 — Pipelines.**
Generalize to N commands. For each adjacent pair create a `pipe()`; dup the
write end onto the left child's stdout and the read end onto the right child's
stdin. The tricky part is **closing every unused pipe fd** in both parent and
children, or the pipeline never sees EOF. Draw the fd diagram on paper first.

**Step 7 — Process groups.**
Put every stage of a pipeline into one group with `setpgid` (from both sides).
Now a pipeline is a single job.

**Step 8 — Terminal & signals (job control).**
- In `init_shell`: become your own process-group leader, grab the terminal
  with `tcsetpgrp`, and ignore SIGINT/SIGTSTP/SIGTTOU/SIGTTIN.
- Children restore default signal handlers before `exec`.
- Foreground jobs: hand terminal to the group, `waitpid(..., WUNTRACED)`,
  reclaim terminal.
- Background jobs (`&`): record in the job table, don't wait.

**Step 9 — SIGCHLD + job table.**
Install a SIGCHLD handler that sets a flag; reap with `waitpid(WNOHANG |
WUNTRACED | WCONTINUED)` in the main loop. Implement `jobs`, `fg`, `bg`
(resume with `kill(-pgid, SIGCONT)`).

**Testing checklist**
- `sleep 5 | sleep 5` — both stages share a pgid (`ps -o pid,pgid,cmd`).
- `yes | head -1` — the pipe closes cleanly (no hang).
- `Ctrl-C` during `sleep 100` kills the job but not the shell.
- `Ctrl-Z` then `jobs`/`fg`/`bg` — stop and resume works.
- `sort < in > out` — redirection order-independent.

---

## 9. Files

| File       | Purpose                                            |
|------------|----------------------------------------------------|
| `msh.c`    | The entire shell (REPL, lexer, parser, executor, job control). |
| `Makefile` | Build recipes (`make`, `make debug`, `make clean`). |
| `README.md`| This document.                                     |

---

## 10. Further reading

- *The GNU C Library Manual* — "Implementing a Job Control Shell" (the
  canonical reference this design follows).
- `man 2 fork`, `execve`, `pipe`, `dup2`, `waitpid`, `setpgid`, `tcsetpgrp`.
- Kerrisk, *The Linux Programming Interface*, chapters on processes, pipes,
  signals, and terminals (34: process groups & job control).
