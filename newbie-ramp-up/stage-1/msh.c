/*
 * msh - a mini shell with job control and I/O redirection
 * -------------------------------------------------------
 * Stage 1 of the virtualization ramp-up: user-space systems programming.
 *
 * This single-file shell demonstrates the core Linux process APIs that every
 * hypervisor/kernel engineer must understand cold:
 *   - process creation with fork()/execvp()
 *   - stitching processes together with pipe()/dup2()
 *   - redirecting file descriptors to/from files (<, >, >>)
 *   - job control: foreground/background groups, terminal ownership,
 *     and the SIGCHLD/SIGTSTP/SIGINT signal dance.
 *
 * It is intentionally written to be read top-to-bottom as a teaching
 * artifact. See README.md for the architectural walkthrough.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <limits.h>
#include <termios.h>
#include <sys/types.h>
#include <sys/wait.h>

/* ------------------------------------------------------------------ */
/* Compile-time limits. Kept small and explicit for clarity.          */
/* ------------------------------------------------------------------ */
#define MSH_MAX_LINE 4096   /* longest command line we will read       */
#define MSH_MAX_ARGS 128    /* max argv entries per command            */
#define MSH_MAX_CMDS 16     /* max commands in a single pipeline       */
#define MSH_MAX_JOBS 64     /* size of the job table                   */

/* ------------------------------------------------------------------ */
/* Data model                                                          */
/* ------------------------------------------------------------------ */

/*
 * A single command within a pipeline, e.g. `grep foo` in `cat x | grep foo`.
 * Redirections are per-command because only the first/last stage of a
 * pipeline is normally redirected, but the model supports any stage.
 */
typedef struct {
    char *argv[MSH_MAX_ARGS]; /* NULL-terminated argument vector       */
    int   argc;
    char *infile;             /* filename for `<`  or NULL             */
    char *outfile;            /* filename for `>`/`>>` or NULL         */
    int   append;             /* 1 if `>>`, 0 if `>`                   */
} command_t;

/* Job states we track for the `jobs` builtin. */
typedef enum { JOB_RUNNING, JOB_STOPPED, JOB_DONE } job_state_t;

typedef struct {
    int         id;           /* small job number shown to the user    */
    pid_t       pgid;         /* process group id of the job           */
    job_state_t state;
    int         used;         /* slot occupied?                        */
    char        cmdline[MSH_MAX_LINE];
} job_t;

static job_t   jobs[MSH_MAX_JOBS];
static int     next_job_id = 1;
static pid_t   shell_pgid;
static int     shell_terminal;   /* fd of the controlling terminal     */
static struct termios shell_tmodes;

/* ------------------------------------------------------------------ */
/* Job table helpers                                                   */
/* ------------------------------------------------------------------ */

static job_t *job_add(pid_t pgid, job_state_t state, const char *cmdline)
{
    for (int i = 0; i < MSH_MAX_JOBS; i++) {
        if (!jobs[i].used) {
            jobs[i].used  = 1;
            jobs[i].id    = next_job_id++;
            jobs[i].pgid  = pgid;
            jobs[i].state = state;
            strncpy(jobs[i].cmdline, cmdline, MSH_MAX_LINE - 1);
            jobs[i].cmdline[MSH_MAX_LINE - 1] = '\0';
            return &jobs[i];
        }
    }
    fprintf(stderr, "msh: job table full\n");
    return NULL;
}

static job_t *job_find_by_pgid(pid_t pgid)
{
    for (int i = 0; i < MSH_MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].pgid == pgid)
            return &jobs[i];
    return NULL;
}

static job_t *job_find_by_id(int id)
{
    for (int i = 0; i < MSH_MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].id == id)
            return &jobs[i];
    return NULL;
}

static void job_remove(job_t *j)
{
    if (j)
        memset(j, 0, sizeof(*j));
}

/*
 * Reap any children that have changed state without blocking.
 * WNOHANG lets us poll; WUNTRACED/WCONTINUED report stop/continue events
 * so the job table stays accurate for background jobs.
 */
static void reap_children(void)
{
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG | WUNTRACED | WCONTINUED)) > 0) {
        job_t *j = job_find_by_pgid(pid); /* leader pid == pgid here */
        if (!j)
            continue;
        if (WIFSTOPPED(status)) {
            j->state = JOB_STOPPED;
            fprintf(stderr, "\n[%d] Stopped\t%s\n", j->id, j->cmdline);
        } else if (WIFCONTINUED(status)) {
            j->state = JOB_RUNNING;
        } else if (WIFEXITED(status) || WIFSIGNALED(status)) {
            fprintf(stderr, "\n[%d] Done\t%s\n", j->id, j->cmdline);
            job_remove(j);
        }
    }
}

/* SIGCHLD handler: just flag; we reap in the main loop to stay async-safe. */
static volatile sig_atomic_t child_event = 0;
static void sigchld_handler(int signo) { (void)signo; child_event = 1; }

/* ------------------------------------------------------------------ */
/* Tokenizer + parser                                                  */
/* ------------------------------------------------------------------ */

/*
 * Split a raw line into tokens. Operator characters | < > & are treated as
 * standalone tokens, and >> is recognized as a single two-char operator.
 * Tokens point into a small static scratch buffer so we can NUL-terminate
 * each operator without clobbering adjacent words. This is a deliberately
 * small tokenizer: no quoting or variable expansion, which keeps the focus
 * on the OS concepts rather than shell-grammar minutiae.
 */
static char tok_scratch[MSH_MAX_LINE * 2];

static int tokenize(char *line, char *tokens[], int max)
{
    int n = 0;
    char *out = tok_scratch;
    char *p = line;

    while (*p && n < max - 1) {
        /* skip whitespace */
        if (*p == ' ' || *p == '\t' || *p == '\n') { p++; continue; }

        if (*p == '|' || *p == '<' || *p == '&') {
            tokens[n++] = out;
            *out++ = *p++;
            *out++ = '\0';
            continue;
        }
        if (*p == '>') {
            tokens[n++] = out;
            *out++ = *p++;
            if (*p == '>') { *out++ = *p++; }   /* >> */
            *out++ = '\0';
            continue;
        }

        /* ordinary word: copy until whitespace or an operator char */
        tokens[n++] = out;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' &&
               *p != '|' && *p != '<' && *p != '>' && *p != '&')
            *out++ = *p++;
        *out++ = '\0';
    }
    tokens[n] = NULL;
    return n;
}

/*
 * Turn a token list into an array of command_t connected by pipes.
 * Returns the number of commands, or -1 on parse error. Sets *background.
 */
static int parse_pipeline(char *tokens[], int ntok,
                          command_t cmds[], int *background)
{
    int ncmd = 0;
    *background = 0;
    command_t *cur = &cmds[0];
    memset(cur, 0, sizeof(*cur));
    ncmd = 1;

    for (int i = 0; i < ntok; i++) {
        char *t = tokens[i];
        if (strcmp(t, "|") == 0) {
            if (cur->argc == 0) {
                fprintf(stderr, "msh: syntax error near '|'\n");
                return -1;
            }
            cur->argv[cur->argc] = NULL;
            if (ncmd >= MSH_MAX_CMDS) {
                fprintf(stderr, "msh: pipeline too long\n");
                return -1;
            }
            cur = &cmds[ncmd++];
            memset(cur, 0, sizeof(*cur));
        } else if (strcmp(t, "<") == 0) {
            if (++i >= ntok) { fprintf(stderr, "msh: expected file after '<'\n"); return -1; }
            cur->infile = tokens[i];
        } else if (strcmp(t, ">") == 0) {
            if (++i >= ntok) { fprintf(stderr, "msh: expected file after '>'\n"); return -1; }
            cur->outfile = tokens[i];
            cur->append = 0;
        } else if (strcmp(t, ">>") == 0) {
            if (++i >= ntok) { fprintf(stderr, "msh: expected file after '>>'\n"); return -1; }
            cur->outfile = tokens[i];
            cur->append = 1;
        } else if (strcmp(t, "&") == 0) {
            *background = 1;
        } else {
            if (cur->argc >= MSH_MAX_ARGS - 1) {
                fprintf(stderr, "msh: too many arguments\n");
                return -1;
            }
            cur->argv[cur->argc++] = t;
        }
    }
    cur->argv[cur->argc] = NULL;
    if (cur->argc == 0 && ncmd == 1)
        return 0; /* empty line */
    return ncmd;
}

/* ------------------------------------------------------------------ */
/* Builtins                                                            */
/* ------------------------------------------------------------------ */

static void print_jobs(void)
{
    for (int i = 0; i < MSH_MAX_JOBS; i++) {
        if (!jobs[i].used)
            continue;
        const char *s = jobs[i].state == JOB_RUNNING ? "Running" :
                        jobs[i].state == JOB_STOPPED ? "Stopped" : "Done";
        printf("[%d] %d %s\t%s\n", jobs[i].id, jobs[i].pgid, s, jobs[i].cmdline);
    }
}

/* Give the terminal to `pgid`, wait for it, then take it back. */
static void put_job_foreground(pid_t pgid, int cont, job_t *j)
{
    tcsetpgrp(shell_terminal, pgid);
    if (cont) {
        if (kill(-pgid, SIGCONT) < 0)
            perror("msh: kill(SIGCONT)");
    }

    int status;
    pid_t pid;
    do {
        pid = waitpid(-pgid, &status, WUNTRACED);
    } while (pid > 0 && !WIFEXITED(status) && !WIFSIGNALED(status) &&
             !WIFSTOPPED(status));

    if (pid > 0 && WIFSTOPPED(status) && j) {
        j->state = JOB_STOPPED;
        fprintf(stderr, "\n[%d] Stopped\t%s\n", j->id, j->cmdline);
    } else if (j) {
        job_remove(j);
    }

    /* Reclaim the terminal and restore the shell's terminal modes. */
    tcsetpgrp(shell_terminal, shell_pgid);
    tcgetattr(shell_terminal, &shell_tmodes);
}

/*
 * Returns 1 if the command was a builtin (and handled it), 0 otherwise.
 * Builtins that must affect the shell itself (cd, exit) cannot run in a
 * child process, hence they are handled before forking.
 */
static int run_builtin(command_t *c)
{
    if (c->argc == 0)
        return 1;
    if (strcmp(c->argv[0], "exit") == 0) {
        exit(c->argc > 1 ? atoi(c->argv[1]) : 0);
    }
    if (strcmp(c->argv[0], "cd") == 0) {
        const char *dir = c->argv[1] ? c->argv[1] : getenv("HOME");
        if (!dir) dir = "/";
        if (chdir(dir) != 0)
            perror("msh: cd");
        return 1;
    }
    if (strcmp(c->argv[0], "jobs") == 0) {
        print_jobs();
        return 1;
    }
    if (strcmp(c->argv[0], "help") == 0) {
        printf("msh builtins: cd, exit, jobs, fg, bg, help\n");
        printf("features: pipes (|), redirection (< > >>), background (&),\n");
        printf("          Ctrl-C (SIGINT) and Ctrl-Z (SIGTSTP) job control\n");
        return 1;
    }
    if (strcmp(c->argv[0], "fg") == 0 || strcmp(c->argv[0], "bg") == 0) {
        int id = c->argv[1] ? atoi(c->argv[1]) : (next_job_id - 1);
        job_t *j = job_find_by_id(id);
        if (!j) {
            fprintf(stderr, "msh: %s: no such job %d\n", c->argv[0], id);
            return 1;
        }
        if (strcmp(c->argv[0], "fg") == 0) {
            j->state = JOB_RUNNING;
            put_job_foreground(j->pgid, 1, j);
        } else {
            j->state = JOB_RUNNING;
            if (kill(-j->pgid, SIGCONT) < 0)
                perror("msh: kill(SIGCONT)");
            printf("[%d] %s &\n", j->id, j->cmdline);
        }
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Redirection helper (runs in the child, after fork)                  */
/* ------------------------------------------------------------------ */
static void apply_redirection(command_t *c)
{
    if (c->infile) {
        int fd = open(c->infile, O_RDONLY);
        if (fd < 0) { perror("msh: open <"); _exit(1); }
        dup2(fd, STDIN_FILENO);
        close(fd);
    }
    if (c->outfile) {
        int flags = O_WRONLY | O_CREAT | (c->append ? O_APPEND : O_TRUNC);
        int fd = open(c->outfile, flags, 0644);
        if (fd < 0) { perror("msh: open >"); _exit(1); }
        dup2(fd, STDOUT_FILENO);
        close(fd);
    }
}

/* ------------------------------------------------------------------ */
/* Pipeline execution                                                  */
/* ------------------------------------------------------------------ */

/*
 * Launch a pipeline of `ncmd` commands. All processes are placed into a
 * single process group (the leader's pid), which is the unit of job control.
 */
static void run_pipeline(command_t cmds[], int ncmd, int background,
                         const char *cmdline)
{
    int prev_read = -1;       /* read end carried from the previous pipe */
    pid_t pgid = 0;
    int pipefd[2];

    for (int i = 0; i < ncmd; i++) {
        int have_next = (i < ncmd - 1);
        if (have_next && pipe(pipefd) < 0) {
            perror("msh: pipe");
            return;
        }

        pid_t pid = fork();
        if (pid < 0) {
            perror("msh: fork");
            return;
        }

        if (pid == 0) {
            /* -------- child -------- */
            /* Put ourselves in the job's process group. */
            pid_t child_pgid = pgid ? pgid : getpid();
            setpgid(0, child_pgid);
            if (!background)
                tcsetpgrp(shell_terminal, child_pgid);

            /* Restore default signal handling in the child. */
            signal(SIGINT,  SIG_DFL);
            signal(SIGTSTP, SIG_DFL);
            signal(SIGTTOU, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);

            /* Wire up the pipe file descriptors. */
            if (prev_read != -1) {
                dup2(prev_read, STDIN_FILENO);
                close(prev_read);
            }
            if (have_next) {
                close(pipefd[0]);
                dup2(pipefd[1], STDOUT_FILENO);
                close(pipefd[1]);
            }
            /* File redirection overrides pipe wiring where specified. */
            apply_redirection(&cmds[i]);

            execvp(cmds[i].argv[0], cmds[i].argv);
            fprintf(stderr, "msh: %s: %s\n", cmds[i].argv[0], strerror(errno));
            _exit(127);
        }

        /* -------- parent -------- */
        if (pgid == 0)
            pgid = pid;                 /* first child leads the group */
        setpgid(pid, pgid);             /* race-free: set from both sides */

        if (prev_read != -1)
            close(prev_read);
        if (have_next) {
            close(pipefd[1]);
            prev_read = pipefd[0];
        }
    }

    if (background) {
        job_t *j = job_add(pgid, JOB_RUNNING, cmdline);
        if (j)
            printf("[%d] %d\n", j->id, pgid);
    } else {
        job_t *j = job_add(pgid, JOB_RUNNING, cmdline);
        put_job_foreground(pgid, 0, j);
    }
}

/* ------------------------------------------------------------------ */
/* Shell initialization: become a job-control-aware session leader.    */
/* ------------------------------------------------------------------ */
static void init_shell(void)
{
    shell_terminal = STDIN_FILENO;

    /* If not running interactively (e.g. piped input), skip job control. */
    if (!isatty(shell_terminal))
        return;

    /* Wait until we are in the foreground before grabbing the terminal. */
    while (tcgetpgrp(shell_terminal) != (shell_pgid = getpgrp()))
        kill(-shell_pgid, SIGTTIN);

    /* Ignore the interactive and job-control signals in the shell itself. */
    signal(SIGINT,  SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);

    struct sigaction sa = {0};
    sa.sa_handler = sigchld_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);

    /* Put ourselves in our own process group and take the terminal. */
    shell_pgid = getpid();
    if (setpgid(shell_pgid, shell_pgid) < 0 && errno != EPERM)
        perror("msh: setpgid");
    tcsetpgrp(shell_terminal, shell_pgid);
    tcgetattr(shell_terminal, &shell_tmodes);
}

/* ------------------------------------------------------------------ */
/* REPL                                                                */
/* ------------------------------------------------------------------ */
int main(void)
{
    init_shell();

    char line[MSH_MAX_LINE];
    char linecopy[MSH_MAX_LINE];
    char *tokens[MSH_MAX_ARGS];
    command_t cmds[MSH_MAX_CMDS];

    for (;;) {
        if (child_event) {
            child_event = 0;
            reap_children();
        }

        if (isatty(shell_terminal)) {
            char cwd[PATH_MAX];
            if (getcwd(cwd, sizeof(cwd)))
                printf("msh:%s$ ", cwd);
            else
                printf("msh$ ");
            fflush(stdout);
        }

        if (!fgets(line, sizeof(line), stdin)) {
            if (feof(stdin)) { printf("\n"); break; }
            if (errno == EINTR) { clearerr(stdin); continue; }
            perror("msh: fgets");
            continue;
        }

        /* Keep a pristine copy for the job table / display. */
        strncpy(linecopy, line, sizeof(linecopy) - 1);
        linecopy[sizeof(linecopy) - 1] = '\0';
        linecopy[strcspn(linecopy, "\n")] = '\0';

        int ntok = tokenize(line, tokens, MSH_MAX_ARGS);
        if (ntok == 0)
            continue;

        int background = 0;
        int ncmd = parse_pipeline(tokens, ntok, cmds, &background);
        if (ncmd <= 0)
            continue;

        /* A single builtin runs in the shell process (no fork). */
        if (ncmd == 1 && run_builtin(&cmds[0]))
            continue;

        run_pipeline(cmds, ncmd, background, linecopy);
    }
    return 0;
}
