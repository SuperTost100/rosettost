//! Child processes (CreateProcess through posix_spawn), process handles, anonymous pipes
//! (socket pairs, so PeekNamedPipe can look ahead), named pipes (Unix domain sockets in a
//! per-user folder) and Toolhelp snapshots.

/// Forward declarations the C runtime glue uses to start children through this glue, emitted
/// before it.
pub const PROC_SPAWN_DECLS_C: &str = r#"
#define RT_HAVE_PROC_SPAWN 1
static uint64_t rt_proc_spawn_crt(const char *path, char **argv, char **envp, bool search, int *err);
static int rt_proc_exec_crt(const char *path, char **argv, char **envp, bool search);
static uint64_t rt_win_get_exit_code_process(uint64_t h, uint32_t *code);
"#;

pub const GLUE_PROCESS_C: &str = r#"
#include <spawn.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <poll.h>
#ifdef __APPLE__
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#endif

/* Windows has no SIGPIPE: writes to a closed pipe or socket fail with an error instead. Children
   get the default disposition back (POSIX_SPAWN_SETSIGDEF). */
static uint64_t g_proc_start_ft = 0;
static uint64_t rt_now_ft(void) {
    struct timeval tv; gettimeofday(&tv, NULL);
    return ((uint64_t)tv.tv_sec + 11644473600ULL) * 10000000ULL + (uint64_t)tv.tv_usec * 10ULL;
}
static uint64_t rt_named_pipe_open(const char *path, uint32_t access);
__attribute__((constructor)) static void rt_process_glue_init(void) {
    signal(SIGPIPE, SIG_IGN);
    g_proc_start_ft = rt_now_ft();
    g_rt_pipe_open_hook = rt_named_pipe_open;
}

static uint64_t rt_tv_to_100ns(struct timeval tv) { return (uint64_t)tv.tv_sec * 10000000ULL + (uint64_t)tv.tv_usec * 10ULL; }

typedef struct {
    uint64_t creation_ft, exit_ft, kernel_100ns, user_100ns;
    bool terminated;     /* TerminateProcess chose the exit code */
    bool new_group;      /* started with CREATE_NEW_PROCESS_GROUP: its pid is a group ID */
    uint32_t term_code;
    int resume_fd;       /* CREATE_SUSPENDED: write end of the pipe its start waits on, or -1 */
    uint32_t suspend_count; /* of the primary thread: CREATE_SUSPENDED and SuspendThread add one */
    RtKObj *job;         /* the job object it belongs to while it runs (holding a reference) */
    uint64_t job_id;     /* the ID of the job it was in, which stays after it ended */
    char image[1024];    /* host path of the program */
} RtProcExt;
static void rt_job_member_exited_locked(RtKObj *proc, RtProcExt *x, bool abnormal);
static uint32_t rt_job_check_new_child(uint32_t flags);
static void rt_job_adopt_locked(RtKObj *proc, uint32_t flags);
/* Serializes making the CREATE_SUSPENDED pipe close-on-exec (pipe2 does it atomically on Linux;
   macOS needs pipe and fcntl) against starting children that inherit handles. */
static pthread_rwlock_t g_proc_fd_lock = PTHREAD_RWLOCK_INITIALIZER;

/* --- Command line to argv, with the rules of the Microsoft C runtime --- */
static char **rt_win_cmdline_to_argv(const char *cmd, int *argc_out) {
    size_t cap = 8, n = 0;
    char **argv = (char**)calloc(cap, sizeof(char*));
    size_t len = strlen(cmd);
    char *buf = (char*)malloc(len + 1);
    if (!argv || !buf) { free(argv); free(buf); return NULL; }
    const char *p = cmd;
    bool first = true;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        size_t o = 0;
        if (first) {
            /* The program name: quotes group, backslashes are literal. */
            if (*p == '"') { p++; while (*p && *p != '"') buf[o++] = *p++; if (*p == '"') p++; }
            else { while (*p && *p != ' ' && *p != '\t') buf[o++] = *p++; }
            first = false;
        } else {
            bool quoted = false;
            while (*p && (quoted || (*p != ' ' && *p != '\t'))) {
                if (*p == '\\') {
                    size_t bs = 0;
                    while (*p == '\\') { bs++; p++; }
                    if (*p == '"') {
                        for (size_t k = 0; k < bs / 2; k++) buf[o++] = '\\';
                        if (bs % 2) { buf[o++] = '"'; p++; }
                    } else {
                        for (size_t k = 0; k < bs; k++) buf[o++] = '\\';
                    }
                } else if (*p == '"') {
                    p++;
                    if (quoted && *p == '"') { buf[o++] = '"'; p++; } /* "" inside quotes */
                    else quoted = !quoted;
                } else {
                    buf[o++] = *p++;
                }
            }
        }
        if (n + 2 > cap) { cap *= 2; char **na = (char**)realloc(argv, cap * sizeof(char*)); if (!na) break; argv = na; }
        argv[n] = (char*)malloc(o + 1);
        if (!argv[n]) break;
        memcpy(argv[n], buf, o); argv[n][o] = '\0';
        n++;
    }
    free(buf);
    argv[n] = NULL;
    *argc_out = (int)n;
    return argv;
}

static void rt_free_argv(char **argv) {
    if (!argv) return;
    for (char **a = argv; *a; a++) free(*a);
    free(argv);
}

/* 0 when host_path is a native program we can start, else the Windows error code. */
static uint32_t rt_check_program(const char *host_path) {
    struct stat st;
    if (stat(host_path, &st) != 0 || S_ISDIR(st.st_mode)) return 2;
    int fd = open(host_path, O_RDONLY);
    if (fd >= 0) {
        char mz[2] = { 0, 0 };
        ssize_t got = read(fd, mz, 2);
        close(fd);
        if (got == 2 && mz[0] == 'M' && mz[1] == 'Z') return 193; /* ERROR_BAD_EXE_FORMAT: a Windows program */
    }
    if (access(host_path, X_OK) != 0) return 193;
    return 0;
}

static bool rt_ends_with_exe(const char *s) {
    size_t n = strlen(s);
    return n > 4 && strcasecmp(s + n - 4, ".exe") == 0;
}

/* Find the program the way CreateProcess does: a path names one file; a bare name is searched
   for in the folder of this program, the current directory and PATH. A native program does not
   end in ".exe", so "tool.exe" also matches a native "tool", even when the Windows "tool.exe"
   is there too. Windows programs without a native build fail with ERROR_BAD_EXE_FORMAT: they
   would need their own translation. */
static uint32_t rt_resolve_program(const char *name, char *out, size_t cap) {
    if (!name || !*name) return 2;
    char cand[2048];
    bool has_sep = strchr(name, '\\') || strchr(name, '/') || strchr(name, ':');
    if (has_sep) {
        char mapped[2048];
        if (!rt_map_win_path(name, mapped, sizeof(mapped))) return g_last_error ? g_last_error : 3;
        if (rt_self_program(mapped, out, cap)) return 0;
        uint32_t err = rt_check_program(mapped);
        /* "dir\tool.exe" also names the native "dir/tool" next to it, which is what a Windows
           program becomes once it is translated, as the search below already allows */
        if ((err == 2 || err == 193) && rt_ends_with_exe(mapped)) {
            snprintf(cand, sizeof(cand), "%.*s", (int)(strlen(mapped) - 4), mapped);
            if (rt_check_program(cand) == 0) { snprintf(out, cap, "%s", cand); return 0; }
        }
        if (err == 0) snprintf(out, cap, "%s", mapped);
        return err;
    }
    char dirs[64][1024];
    int nd = 0;
    char exe_dir[2048];
    pthread_once(&g_host_exe_once, rt_find_host_exe);
    snprintf(exe_dir, sizeof(exe_dir), "%s", g_host_exe);
    char *slash = strrchr(exe_dir, '/');
    if (slash) { *slash = '\0'; snprintf(dirs[nd++], sizeof(dirs[0]), "%s", exe_dir[0] ? exe_dir : "/"); }
    if (getcwd(dirs[nd], sizeof(dirs[0]))) nd++;
    const char *path = getenv("PATH");
    if (path) {
        /* PATH holds host folders split by ':', or Windows ones split by ';' if the app set it. */
        char sep = strchr(path, ';') ? ';' : ':';
        const char *s = path;
        while (*s && nd < 64) {
            const char *e = strchr(s, sep);
            size_t l = e ? (size_t)(e - s) : strlen(s);
            if (l > 0 && l < 1000) {
                char part[1024]; memcpy(part, s, l); part[l] = '\0';
                if (sep == ';') { if (!rt_map_win_path(part, dirs[nd], sizeof(dirs[0]))) dirs[nd][0] = '\0'; }
                else snprintf(dirs[nd], sizeof(dirs[0]), "%s", part);
                if (dirs[nd][0]) nd++;
            }
            if (!e) break;
            s = e + 1;
        }
    }
    uint32_t best = 2;
    for (int i = 0; i < nd; i++) {
        for (int variant = 0; variant < 2; variant++) {
            if (variant == 0) snprintf(cand, sizeof(cand), "%s/%s", dirs[i], name);
            else if (rt_ends_with_exe(name)) snprintf(cand, sizeof(cand), "%s/%.*s", dirs[i], (int)(strlen(name) - 4), name);
            else continue;
            if (rt_self_program(cand, out, cap)) return 0;
            uint32_t err = rt_check_program(cand);
            if (err == 0) { snprintf(out, cap, "%s", cand); return 0; }
            if (err != 2 && best == 2) best = err;
        }
    }
    return best;
}

/* An environment block ("k=v\0...\0\0", UTF-16 or ANSI) as an envp array. */
static char **rt_env_block_to_envp(const void *block, bool unicode) {
    size_t cap = 32, n = 0;
    char **envp = (char**)calloc(cap, sizeof(char*));
    if (!envp) return NULL;
    if (unicode) {
        const uint16_t *w = (const uint16_t*)block;
        while (*w) {
            size_t l = 0; while (w[l]) l++;
            char tmp[8192];
            if (w[0] != '=' && rt_utf16_to_utf8(w, tmp, sizeof(tmp))) {
                if (n + 2 > cap) { cap *= 2; char **ne = (char**)realloc(envp, cap * sizeof(char*)); if (!ne) break; envp = ne; }
                envp[n++] = strdup(tmp);
            }
            w += l + 1;
        }
    } else {
        const char *a = (const char*)block;
        while (*a) {
            size_t l = strlen(a);
            if (a[0] != '=') {
                if (n + 2 > cap) { cap *= 2; char **ne = (char**)realloc(envp, cap * sizeof(char*)); if (!ne) break; envp = ne; }
                envp[n++] = strdup(a);
            }
            a += l + 1;
        }
    }
    envp[n] = NULL;
    return envp;
}

static void *rt_child_reaper(void *p) {
    RtKObj *o = (RtKObj*)p;
    int pid = o->pid;
    int status = 0;
    struct rusage ru; memset(&ru, 0, sizeof(ru));
    /* Wait for the exit without reaping, then reap under the lock: until the process is marked
       ended, its PID can't be reused, so TerminateProcess and job termination never signal an
       unrelated process that got the same PID. */
    siginfo_t si;
    while (waitid(P_PID, (id_t)pid, &si, WEXITED | WNOWAIT) < 0 && errno == EINTR) {}
    pthread_mutex_lock(&g_ko_mu);
    while (wait4(pid, &status, 0, &ru) < 0 && errno == EINTR) {}
    RtProcExt *x = (RtProcExt*)o->ext;
    uint32_t code;
    if (x && x->terminated) code = x->term_code;
    else if (WIFEXITED(status)) code = (uint32_t)WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) code = 128u + (uint32_t)WTERMSIG(status); /* shell convention */
    else code = 1;
    o->exit_code = code;
    if (x) {
        x->exit_ft = rt_now_ft();
        x->user_100ns = rt_tv_to_100ns(ru.ru_utime);
        x->kernel_100ns = rt_tv_to_100ns(ru.ru_stime);
        if (x->resume_fd >= 0) { close(x->resume_fd); x->resume_fd = -1; }
    }
    o->signaled = true;
    if (x && x->job) rt_job_member_exited_locked(o, x, WIFSIGNALED(status) && !x->terminated);
    rt_ko_broadcast_locked();
    rt_ko_unref_locked(o); /* the reaper's reference */
    pthread_mutex_unlock(&g_ko_mu);
    return NULL;
}

static int rt_std_fd_for(uint64_t h, int fallback_fd, int *opened) {
    int fd = rt_handle_to_fd(h);
    if (fd >= 0) return fd;
    if (h == 0 || h == RT_INVALID_HANDLE) {
        /* No handle: the native child gets /dev/null rather than a stray descriptor. */
        int nfd = open("/dev/null", O_RDWR);
        if (nfd >= 0) { *opened = nfd; return nfd; }
    }
    return fallback_fd;
}

/* The process record's destructor: free() itself, which is a macro for x86 guests. */
static void rt_proc_ext_free(void *p) { free(p); }

/* The environment a child starts with: `envp` (or ours) without the variables that describe this
   process to the runtime, plus `extra` entries. A child that is this program again keeps
   ROSETTOST_GUEST_EXE_PATH, so it still finds the files beside its .exe. */
static char **rt_child_envp(char **envp, bool self, char **extra, int nextra) {
    char **src = envp ? envp : environ;
    size_t n = 0;
    while (src && src[n]) n++;
    char **out = (char **)calloc(n + (size_t)nextra + 3, sizeof(char *));
    if (!out) return NULL;
    size_t k = 0;
    bool have_guest = false;
    for (size_t i = 0; i < n; i++) {
        if (strncmp(src[i], "ROSETTOST_INHERITED_MAPS=", 25) == 0 || strncmp(src[i], "ROSETTOST_KEEP_ARGV0=", 21) == 0) continue;
        if (strncmp(src[i], "ROSETTOST_GUEST_EXE_PATH=", 25) == 0) { if (!self) continue; have_guest = true; }
        out[k++] = src[i];
    }
    const char *guest = getenv("ROSETTOST_GUEST_EXE_PATH");
    static char guest_entry[2100];
    if (self && !have_guest && guest && *guest) {
        snprintf(guest_entry, sizeof(guest_entry), "ROSETTOST_GUEST_EXE_PATH=%s", guest);
        out[k++] = guest_entry;
    }
    if (self) out[k++] = (char *)"ROSETTOST_KEEP_ARGV0=1";
    for (int i = 0; i < nextra; i++) out[k++] = extra[i];
    out[k] = NULL;
    return out;
}

/* posix_spawn of `prog` with fds[0..2] as its standard descriptors. Without `inherit` (the
   bInheritHandles argument) the child gets nothing else. With it, the inheritable descriptor
   handles stay open at the same numbers, so their handle values mean the same in the child
   (an inheritable descriptor is one without close-on-exec, see rt_fd_set_inherit), and
   inheritable file mappings travel in ROSETTOST_INHERITED_MAPS, which the child's file mapping
   glue reads at startup. `only` (PROC_THREAD_ATTRIBUTE_HANDLE_LIST, `nonly` handles) narrows
   both to the handles it names.
   shortcut: kernel objects (events, mutexes, threads) are this process's own and are not
   inherited; give them a shared backing if a program passes one to a child. */
static int rt_proc_spawn(pid_t *pid, const char *prog, char **argv, char **envp, const int fds[3],
                         const char *host_cwd, uint32_t flags, bool inherit, bool self,
                         const uint64_t *only, int nonly, int suspend_fd) {
    /* A child created suspended starts as this program, which waits on `suspend_fd` before it
       becomes `prog` (see rt_suspended_start). */
    char native[2048], suspend_env[2200] = "";
    /* The pipe's number in the child: 3 when nothing else is inherited (the descriptors above it
       are closed), else its own number, which no inherited descriptor has (it is close-on-exec). */
    int suspend_child_fd = inherit ? suspend_fd : 3;
    if (suspend_fd >= 0) {
        if (!rt_native_self_exe(native, sizeof(native))) return ENOENT;
        snprintf(suspend_env, sizeof(suspend_env), "ROSETTOST_SUSPENDED_EXEC=%d:%s", suspend_child_fd, prog);
        prog = native;
    }
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    short sflags = POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK;
    sigset_t def, empty;
    sigemptyset(&def); sigaddset(&def, SIGPIPE);
    sigemptyset(&empty);
    posix_spawnattr_setsigdefault(&at, &def);
    posix_spawnattr_setsigmask(&at, &empty);
    if (flags & 0x200u) { sflags |= POSIX_SPAWN_SETPGROUP; posix_spawnattr_setpgroup(&at, 0); } /* CREATE_NEW_PROCESS_GROUP */
#ifdef __APPLE__
    if (!inherit) sflags |= POSIX_SPAWN_CLOEXEC_DEFAULT; /* only the three standard descriptors reach the child */
#endif
    posix_spawnattr_setflags(&at, sflags);
    /* Move the sources out of the way first so one dup2 cannot clobber another's source. */
    int tmp[3];
    for (int i = 0; i < 3; i++) {
        tmp[i] = fcntl(fds[i], F_DUPFD_CLOEXEC, 10);
        if (tmp[i] < 0) tmp[i] = fds[i];
    }
    /* A standard descriptor the parent closed (_close(0) before _spawnv) gives the child
       /dev/null there instead of failing the spawn, as Windows starts it with no such handle. */
    for (int i = 0; i < 3; i++) {
        if (tmp[i] == fds[i] && fcntl(fds[i], F_GETFD) == -1) posix_spawn_file_actions_addopen(&fa, i, "/dev/null", O_RDWR, 0);
        else posix_spawn_file_actions_adddup2(&fa, tmp[i], i);
    }
    /* Mapping descriptors are close-on-exec here: dup2 from a copy onto the same number gives
       the child a descriptor without the flag. */
    int keep[128], keep_tmp[128];
    int nkeep = 0;
    char map_env[4096] = "";
    if (inherit) {
        if (only) {
            for (int fd = 3; fd < 4096; fd++) {
                if (!rt_fd_inheritable(fd)) continue;
                bool listed = false;
                for (int i = 0; i < nonly && !listed; i++) listed = rt_handle_to_fd(only[i]) == fd;
                if (!listed) posix_spawn_file_actions_addclose(&fa, fd);
            }
        }
#if defined(RT_HANDLE_MAP_OFFSET)
        nkeep = rt_map_inherit_list(map_env, sizeof(map_env), keep, 128, only, nonly);
#endif
        for (int i = 0; i < nkeep; i++) {
            keep_tmp[i] = fcntl(keep[i], F_DUPFD_CLOEXEC, 10);
            if (keep_tmp[i] >= 0) posix_spawn_file_actions_adddup2(&fa, keep_tmp[i], keep[i]);
        }
    }
    int suspend_tmp = suspend_fd >= 0 ? fcntl(suspend_fd, F_DUPFD_CLOEXEC, 10) : -1;
    if (suspend_tmp >= 0) posix_spawn_file_actions_adddup2(&fa, suspend_tmp, suspend_child_fd);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
    if (!inherit) posix_spawn_file_actions_addclosefrom_np(&fa, suspend_tmp >= 0 ? 4 : 3);
#endif
    if (host_cwd) posix_spawn_file_actions_addchdir_np(&fa, host_cwd);
    /* A guest environment (a CreateProcess block, the C runtime's copy) has PATH in Windows
       form; the native child gets it back in host form. */
    char **host_env = envp ? rt_env_host_vector(envp) : NULL;
    char *extra[2];
    int nextra = 0;
    if (map_env[0]) extra[nextra++] = map_env;
    if (suspend_env[0]) extra[nextra++] = suspend_env;
    char **child_env = (envp && !host_env) ? NULL : rt_child_envp(host_env, self, extra, nextra);
    if (inherit) pthread_rwlock_rdlock(&g_proc_fd_lock);
    int rc = (suspend_fd >= 0 && suspend_tmp < 0) ? errno : child_env ? posix_spawn(pid, prog, &fa, &at, argv, child_env) : ENOMEM;
    if (inherit) pthread_rwlock_unlock(&g_proc_fd_lock);
    free(child_env);
    rt_free_env_vector(host_env);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    for (int i = 0; i < 3; i++) if (tmp[i] != fds[i]) close(tmp[i]);
    for (int i = 0; i < nkeep; i++) if (keep_tmp[i] >= 0) close(keep_tmp[i]);
    if (suspend_tmp >= 0) close(suspend_tmp);
    return rc;
}

/* The start of a child created suspended. CREATE_SUSPENDED has no posix_spawn equivalent, so
   such a child starts as this program with ROSETTOST_SUSPENDED_EXEC="<fd>:<program>": main calls
   this first, before any guest code, and it blocks reading the pipe at <fd> until ResumeThread
   (or NtResumeProcess) writes a byte, then execs the program with the arguments and environment
   it was started with. The process ID stays the same through the exec, so the handles the
   parent holds keep naming it. When the parent closes the pipe without resuming (it ended), the
   child exits with code 1 instead of starting. */
static void rt_suspended_start(char **argv) {
    const char *v = getenv("ROSETTOST_SUSPENDED_EXEC");
    if (!v) return;
    char *end = NULL;
    long fd = strtol(v, &end, 10);
    if (!end || *end != ':' || fd < 0) return;
    char prog[2048];
    snprintf(prog, sizeof(prog), "%s", end + 1);
    unsetenv("ROSETTOST_SUSPENDED_EXEC");
    char b = 0;
    ssize_t r;
    while ((r = read((int)fd, &b, 1)) < 0 && errno == EINTR) {}
    close((int)fd);
    if (r != 1) _exit(1);
    /* The glue's constructors ignored SIGPIPE; the program starts with the defaults a spawned
       child gets. */
    signal(SIGPIPE, SIG_DFL);
    sigset_t none; sigemptyset(&none); sigprocmask(SIG_SETMASK, &none, NULL);
    execve(prog, argv, environ);
    fprintf(stderr, "[rosettost] could not start %s after CREATE_SUSPENDED: %s\n", prog, strerror(errno));
    _exit(127);
}

/* A process object (and, with ht_out, a primary thread handle naming it) for the child `pid`,
   with a thread that reaps it. 0 when the handle table is full; the child is killed then. */
/* `join_job`: the child joins this process's job (unless `flags` let it break away), before its
   exit can be seen, so a short-lived child is counted too. */
static uint64_t rt_proc_track(pid_t pid, const char *prog, uint32_t flags, uint64_t *ht_out, int resume_fd, bool join_job) {
    RtProcExt *x = (RtProcExt*)calloc(1, sizeof(RtProcExt));
    if (!x) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); if (resume_fd >= 0) close(resume_fd); g_last_error = 8; return 0; }
    x->creation_ft = rt_now_ft();
    x->new_group = (flags & 0x200u) != 0;
    x->resume_fd = resume_fd;
    x->suspend_count = resume_fd >= 0 ? 1u : 0u;
    snprintf(x->image, sizeof(x->image), "%s", prog);
    RtKObj *o = NULL;
    uint64_t hp = rt_ko_create(RT_KO_PROCESS, NULL, &o, NULL);
    if (!hp) { free(x); kill(pid, SIGKILL); waitpid(pid, NULL, 0); if (resume_fd >= 0) close(resume_fd); return 0; }
    pthread_mutex_lock(&g_ko_mu);
    o->pid = (int)pid;
    o->ext = x; o->ext_free = rt_proc_ext_free;
    if (ht_out) {
        *ht_out = rt_ko_add_handle_locked(o); /* the primary thread handle names the same object */
        if (*ht_out) g_khandle_kind[RT_KH_SLOT(*ht_out)] = RT_KH_KIND_PRIMARY_THREAD;
    }
    o->refs++;                                         /* the reaper's reference */
    if (join_job) rt_job_adopt_locked(o, flags);
    pthread_mutex_unlock(&g_ko_mu);
    pthread_t rt;
    if (pthread_create(&rt, NULL, rt_child_reaper, o) == 0) pthread_detach(rt);
    else { pthread_mutex_lock(&g_ko_mu); rt_ko_unref_locked(o); pthread_mutex_unlock(&g_ko_mu); }
    return hp;
}

/* _spawn* of the C runtime: the arguments are joined with spaces, without quoting, into one
   command line that the child splits by the Microsoft rules, as msvcrt does. Every inheritable
   handle reaches the child. Returns the process handle (0 on failure, with errno set). */
/* The program and arguments of a C runtime _spawn* or _exec*: `prog` is the host program (this
   program's native executable when it starts itself, `self`), and the arguments are joined into
   one command line and split again. Returns the argument vector, or NULL with *err. */
static char **rt_crt_child_args(const char *path, char **argv, bool search, char *prog, size_t cap, bool *self, int *err) {
    char rel[2100];
    bool has_sep = strchr(path, '\\') || strchr(path, '/') || strchr(path, ':');
    /* _spawnv without a folder looks in the current directory only; _spawnvp searches. */
    const char *lookup = path;
    if (!search && !has_sep) { snprintf(rel, sizeof(rel), ".\\%s", path); lookup = rel; }
    uint32_t werr = rt_resolve_program(lookup, prog, cap);
    if (werr) { *err = werr == 193u ? ENOEXEC : ENOENT; return NULL; }
    size_t len = 1;
    for (size_t i = 0; argv[i]; i++) len += strlen(argv[i]) + 1;
    char *cmd = (char *)malloc(len);
    if (!cmd) { *err = ENOMEM; return NULL; }
    cmd[0] = '\0';
    for (size_t i = 0; argv[i]; i++) { if (i) strcat(cmd, " "); strcat(cmd, argv[i]); }
    int argc = 0;
    char **child_argv = rt_win_cmdline_to_argv(cmd, &argc);
    free(cmd);
    if (!child_argv) { *err = ENOMEM; return NULL; }
    char native[2048];
    *self = rt_native_self_exe(native, sizeof(native)) && strcmp(native, prog) == 0;
    return child_argv;
}

/* _exec* and _P_OVERLAY: this process becomes the program, with the inheritable handles and
   mappings a spawned child would get. Returns only on failure, with the errno value. */
static int rt_proc_exec_crt(const char *path, char **argv, char **envp, bool search) {
    char prog[2048];
    bool self = false;
    int err = 0;
    char **child_argv = rt_crt_child_args(path, argv, search, prog, sizeof(prog), &self, &err);
    if (!child_argv) return err;
    char map_env[4096] = "";
    int maps[128], nmap = 0;
#if defined(RT_HANDLE_MAP_OFFSET)
    nmap = rt_map_inherit_list(map_env, sizeof(map_env), maps, 128, NULL, 0);
#endif
    for (int i = 0; i < nmap; i++) rt_fd_set_inherit(maps[i], true);
    char *extra[1] = { map_env };
    char **host_env = envp ? rt_env_host_vector(envp) : NULL;
    char **child_env = (envp && !host_env) ? NULL : rt_child_envp(host_env, self, extra, map_env[0] ? 1 : 0);
    fflush(NULL);
    if (child_env) execve(prog, child_argv, child_env);
    err = child_env ? errno : ENOMEM;
    for (int i = 0; i < nmap; i++) rt_fd_set_inherit(maps[i], false);
    free(child_env);
    rt_free_env_vector(host_env);
    rt_free_argv(child_argv);
    return err;
}

static uint64_t rt_proc_spawn_crt(const char *path, char **argv, char **envp, bool search, int *err) {
    char prog[2048];
    bool self = false;
    char **child_argv = rt_crt_child_args(path, argv, search, prog, sizeof(prog), &self, err);
    if (!child_argv) return 0;
    /* A child of a process in a job joins the job, as with CreateProcess. */
    uint32_t job_err = rt_job_check_new_child(0u);
    if (job_err) { rt_free_argv(child_argv); *err = job_err == 1816u ? EAGAIN : EACCES; return 0; }
    const int fds[3] = { 0, 1, 2 };
    pid_t pid = -1;
    int rc = rt_proc_spawn(&pid, prog, child_argv, envp, fds, NULL, 0u, true, self, NULL, 0, -1);
    rt_free_argv(child_argv);
    if (rc != 0) { *err = rc; return 0; }
    uint64_t hp = rt_proc_track(pid, prog, 0u, NULL, -1, true);
    if (!hp) *err = EAGAIN;
    return hp;
}

/* CreateProcessA/W after string conversion. si points at STARTUPINFO(EX)W/A (the layouts match
   for the fields used here), pi at PROCESS_INFORMATION. */
static uint64_t rt_win_create_process(const char *app, const char *cmdline, bool inherit, uint32_t flags, const void *env,
                                      const char *cwd, const uint8_t *si, uint8_t *pi) {
    if (!app && !cmdline) { g_last_error = 87; return 0; }
    uint32_t job_err = rt_job_check_new_child(flags);
    if (job_err) { g_last_error = job_err; return 0; }
    int argc = 0;
    char **argv;
    if (cmdline) argv = rt_win_cmdline_to_argv(cmdline, &argc);
    else {
        /* Only the application name: it is the whole program path, spaces included. */
        argv = (char**)calloc(2, sizeof(char*));
        if (argv) { argv[0] = strdup(app); argc = argv[0] ? 1 : 0; }
    }
    if (!argv) { g_last_error = 8; return 0; }
    if (argc == 0) { rt_free_argv(argv); g_last_error = 87; return 0; }
    char prog[2048];
    uint32_t err = rt_resolve_program(app ? app : argv[0], prog, sizeof(prog));
    if (err) { rt_free_argv(argv); g_last_error = err; return 0; }

    const uint64_t *only = NULL;
    int nonly = 0;
    if (si && (flags & 0x80000u)) { /* EXTENDED_STARTUPINFO_PRESENT */
        uint64_t list = 0; memcpy(&list, si + 104, 8);
        if (list) {
            uint32_t used = 0; memcpy(&used, (const void*)(uintptr_t)(list + 4), 4);
            for (uint32_t i = 0; i < used && i < 64; i++) {
                uint64_t attr = 0, value = 0, size = 0;
                memcpy(&attr, (const void*)(uintptr_t)(list + 16 + 24ULL * i), 8);
                memcpy(&value, (const void*)(uintptr_t)(list + 24 + 24ULL * i), 8);
                memcpy(&size, (const void*)(uintptr_t)(list + 32 + 24ULL * i), 8);
                /* Reparenting, pseudo consoles and job lists have no POSIX equivalent; mitigation
                   policies only narrow what a child may do. */
                if (attr == 0x20000u || attr == 0x20016u || attr == 0x2000Du) { rt_free_argv(argv); g_last_error = 50; return 0; }
                /* PROC_THREAD_ATTRIBUTE_HANDLE_LIST: only these handles are inherited. */
                if (attr == 0x20002u) {
                    if (!value || size % 8u) { rt_free_argv(argv); g_last_error = 87; return 0; }
                    only = (const uint64_t *)(uintptr_t)value;
                    nonly = (int)(size / 8u);
                }
            }
        }
    }

    char host_cwd[2048];
    if (cwd && !rt_map_win_path(cwd, host_cwd, sizeof(host_cwd))) { rt_free_argv(argv); return 0; }
    if (cwd) {
        struct stat st;
        if (stat(host_cwd, &st) != 0 || !S_ISDIR(st.st_mode)) { rt_free_argv(argv); g_last_error = 267; return 0; } /* ERROR_DIRECTORY */
    }
    char **envp = env ? rt_env_block_to_envp(env, (flags & 0x400u) != 0) : NULL;

    uint64_t hs[3] = { g_std_handles[0], g_std_handles[1], g_std_handles[2] };
    if (si) {
        uint32_t si_flags = 0; memcpy(&si_flags, si + 60, 4);
        if (si_flags & 0x100u) { memcpy(&hs[0], si + 80, 8); memcpy(&hs[1], si + 88, 8); memcpy(&hs[2], si + 96, 8); }
    }
    int opened[3] = { -1, -1, -1 };
    int fds[3];
    for (int i = 0; i < 3; i++) fds[i] = rt_std_fd_for(hs[i], i, &opened[i]);

    char native[2048];
    bool self = rt_native_self_exe(native, sizeof(native)) && strcmp(native, prog) == 0;
    /* CREATE_SUSPENDED: the child waits on a pipe until its primary thread is resumed. Both
       ends are close-on-exec, so no other child inherits them. */
    int susp[2] = { -1, -1 };
    if (flags & 4u) {
#ifdef __linux__
        int prc = pipe2(susp, O_CLOEXEC);
#else
        pthread_rwlock_wrlock(&g_proc_fd_lock);
        int prc = pipe(susp);
        if (prc == 0) { fcntl(susp[0], F_SETFD, FD_CLOEXEC); fcntl(susp[1], F_SETFD, FD_CLOEXEC); }
        pthread_rwlock_unlock(&g_proc_fd_lock);
#endif
        if (prc != 0) { rt_free_argv(argv); if (envp) rt_free_argv(envp); g_last_error = rt_errno_to_win32(errno); return 0; }
    }
    pid_t pid = -1;
    int rc = rt_proc_spawn(&pid, prog, argv, envp, fds, cwd ? host_cwd : NULL, flags, inherit, self, only, nonly, susp[0]);
    for (int i = 0; i < 3; i++) if (opened[i] >= 0) close(opened[i]);
    rt_free_argv(argv);
    if (envp) rt_free_argv(envp);
    if (susp[0] >= 0) close(susp[0]);
    if (rc != 0) { if (susp[1] >= 0) close(susp[1]); g_last_error = (rc == ENOENT) ? 2u : (rc == ENOEXEC) ? 193u : rt_errno_to_win32(rc); return 0; }

    uint64_t ht = 0;
    uint64_t hp = rt_proc_track(pid, prog, flags, &ht, susp[1], true);
    if (!hp) return 0;
    if (pi) {
        uint32_t upid = (uint32_t)pid;
        memcpy(pi + 0, &hp, 8);
        memcpy(pi + 8, &ht, 8);
        memcpy(pi + 16, &upid, 4);
        memcpy(pi + 20, &upid, 4);
    } else {
        rt_win_close_handle(hp);
        rt_win_close_handle(ht);
    }
    g_last_error = 0;
    return 1;
}

static uint64_t rt_win_create_process_w(const uint16_t *app, const uint16_t *cmd, bool inherit, uint32_t flags, const void *env,
                                        const uint16_t *cwd, const uint8_t *si, uint8_t *pi) {
    char app8[2048], cwd8[2048];
    size_t clen = 0;
    if (cmd) while (cmd[clen]) clen++;
    char *cmd8 = cmd ? (char*)malloc(clen * 3 + 1) : NULL;
    if ((app && !rt_utf16_to_utf8(app, app8, sizeof(app8))) || (cwd && !rt_utf16_to_utf8(cwd, cwd8, sizeof(cwd8)))
        || (cmd && (!cmd8 || !rt_utf16_to_utf8(cmd, cmd8, clen * 3 + 1)))) {
        free(cmd8); g_last_error = 206; return 0;
    }
    uint64_t r = rt_win_create_process(app ? app8 : NULL, cmd8, inherit, flags, env, cwd ? cwd8 : NULL, si, pi);
    free(cmd8);
    return r;
}

/* The process object a handle names (with g_ko_mu held), or NULL. */
static RtKObj *rt_proc_get_locked(uint64_t h) {
    RtKObj *o = rt_ko_get_locked(h);
    return (o && o->type == RT_KO_PROCESS) ? o : NULL;
}

static uint64_t rt_win_get_exit_code_process(uint64_t h, uint32_t *code) {
    if (!code) { g_last_error = 998; return 0; }
    if (h == RT_PSEUDO_PROCESS) { *code = 259; return 1; } /* STILL_ACTIVE */
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_proc_get_locked(h);
    if (!o) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    if (!o->signaled && o->foreign && kill(o->pid, 0) != 0 && errno == ESRCH) o->signaled = true;
    *code = o->signaled ? o->exit_code : 259u;
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

/* OpenProcess: the handle keeps the rights asked for (GENERIC_ALL and MAXIMUM_ALLOWED give all).
   IDs that are not positive host PIDs name no process: kill() would read them as groups. */
static void rt_set_handle_access(uint64_t h, uint32_t access) {
    if (!RT_KH_IN_RANGE(h)) return;
    if (access & 0x12000000u) access = 0x1FFFFFu;
    pthread_mutex_lock(&g_ko_mu);
    g_khandle_access[RT_KH_SLOT(h)] = access;
    pthread_mutex_unlock(&g_ko_mu);
}

static uint64_t rt_win_open_process(uint32_t access, uint32_t pid) {
    if (pid == 0 || pid > 0x7FFFFFFFu) { g_last_error = 87; return 0; }
    uint64_t h = 0;
    if (pid == (uint32_t)getpid()) h = rt_ko_self_process_handle();
    else {
        pthread_mutex_lock(&g_ko_mu);
        for (size_t i = 0; i < RT_MAX_KOBJS && !h; i++) {
            if (g_kobjs[i].type == RT_KO_PROCESS && g_kobjs[i].pid == (int)pid && !g_kobjs[i].foreign) h = rt_ko_add_handle_locked(&g_kobjs[i]);
        }
        pthread_mutex_unlock(&g_ko_mu);
        if (!h) {
            if (kill((pid_t)pid, 0) != 0 && errno == ESRCH) { g_last_error = 87; return 0; }
            RtKObj *o = NULL;
            h = rt_ko_create(RT_KO_PROCESS, NULL, &o, NULL);
            if (h) { pthread_mutex_lock(&g_ko_mu); o->pid = (int)pid; o->foreign = true; pthread_mutex_unlock(&g_ko_mu); }
        }
    }
    rt_set_handle_access(h, access);
    return h;
}

static uint64_t rt_win_terminate_process(uint64_t h, uint32_t code) {
    if (!(rt_ko_handle_access(h) & 0x1u)) { g_last_error = 5; return 0; } /* PROCESS_TERMINATE not granted */
    /* Like Windows, terminating this process runs no DLL detach and flushes no CRT buffers. */
    if (rt_is_self_process(h)) { rt_run_exit_hook(); _exit((int)code); }
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_proc_get_locked(h);
    if (!o) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    if (o->signaled) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 5; return 0; } /* already ended */
    int pid = o->pid;
    if (pid <= 0) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; } /* never signal a group */
    RtProcExt *x = (RtProcExt*)o->ext;
    if (x) { x->terminated = true; x->term_code = code; }
    if (kill(pid, SIGKILL) != 0) {
        int e = errno;
        if (x) x->terminated = false;
        pthread_mutex_unlock(&g_ko_mu);
        g_last_error = (e == EPERM) ? 5u : (e == ESRCH) ? 5u : rt_errno_to_win32(e);
        return 0;
    }
    if (o->foreign) { o->exit_code = code; o->signaled = true; rt_ko_broadcast_locked(); }
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

static uint64_t rt_win_get_process_id(uint64_t h) {
    if (h == RT_PSEUDO_PROCESS) return (uint64_t)(uint32_t)getpid();
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_proc_get_locked(h);
    uint64_t pid = o ? (uint64_t)(uint32_t)o->pid : 0;
    pthread_mutex_unlock(&g_ko_mu);
    if (!pid) g_last_error = 6;
    return pid;
}

static void rt_put_ft(uint8_t *dst, uint64_t v) { if (dst) memcpy(dst, &v, 8); }

static uint64_t rt_win_get_process_times(uint64_t h, uint8_t *create, uint8_t *exitt, uint8_t *kern, uint8_t *user) {
    if (rt_is_self_process(h)) {
        struct rusage ru; getrusage(RUSAGE_SELF, &ru);
        rt_put_ft(create, g_proc_start_ft); rt_put_ft(exitt, 0);
        rt_put_ft(kern, rt_tv_to_100ns(ru.ru_stime)); rt_put_ft(user, rt_tv_to_100ns(ru.ru_utime));
        return 1;
    }
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_proc_get_locked(h);
    RtProcExt *x = o ? (RtProcExt*)o->ext : NULL;
    if (!o || !x) { pthread_mutex_unlock(&g_ko_mu); g_last_error = o ? 5u : 6u; return 0; }
    rt_put_ft(create, x->creation_ft); rt_put_ft(exitt, o->signaled ? x->exit_ft : 0);
    rt_put_ft(kern, x->kernel_100ns); rt_put_ft(user, x->user_100ns);
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

/* CPU times of the calling thread. Other threads fail with ERROR_NOT_SUPPORTED. */
static uint64_t rt_win_get_thread_times(uint64_t h, uint8_t *create, uint8_t *exitt, uint8_t *kern, uint8_t *user) {
    if (rt_handle_thread_id(h) != (uint32_t)rt_thread_id()) { g_last_error = rt_handle_thread_id(h) ? 50u : 6u; return 0; }
    uint64_t k = 0, u = 0;
#ifdef __APPLE__
    mach_port_t t = mach_thread_self();
    thread_basic_info_data_t info;
    mach_msg_type_number_t cnt = THREAD_BASIC_INFO_COUNT;
    if (thread_info(t, THREAD_BASIC_INFO, (thread_info_t)&info, &cnt) == KERN_SUCCESS) {
        u = (uint64_t)info.user_time.seconds * 10000000ULL + (uint64_t)info.user_time.microseconds * 10ULL;
        k = (uint64_t)info.system_time.seconds * 10000000ULL + (uint64_t)info.system_time.microseconds * 10ULL;
    }
    mach_port_deallocate(mach_task_self(), t);
#else
    struct rusage ru;
    if (getrusage(RUSAGE_THREAD, &ru) == 0) { u = rt_tv_to_100ns(ru.ru_utime); k = rt_tv_to_100ns(ru.ru_stime); }
#endif
    rt_put_ft(create, g_proc_start_ft); rt_put_ft(exitt, 0);
    rt_put_ft(kern, k); rt_put_ft(user, u);
    return 1;
}

static uint64_t rt_full_affinity(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n <= 0) n = 1;
    return n >= 64 ? ~0ULL : ((1ULL << n) - 1ULL);
}

/* Priority classes map onto nice values. Raising priority needs root on the Mac, as on Linux. */
static int rt_class_to_nice(uint32_t cls) {
    switch (cls) {
    case 0x40u: return 19;     /* IDLE */
    case 0x4000u: return 10;   /* BELOW_NORMAL */
    case 0x20u: return 0;      /* NORMAL */
    case 0x8000u: return -5;   /* ABOVE_NORMAL */
    case 0x80u: return -10;    /* HIGH */
    case 0x100u: return -20;   /* REALTIME */
    default: return 100;
    }
}

static uint64_t rt_win_set_priority_class(uint64_t h, uint32_t cls) {
    uint32_t pid = (uint32_t)rt_win_get_process_id(h);
    if (!pid) return 0;
    if (cls == 0x100000u) cls = 0x40u; else if (cls == 0x200000u) cls = 0x20u; /* background mode */
    int nice_v = rt_class_to_nice(cls);
    if (nice_v == 100) { g_last_error = 87; return 0; }
    if (setpriority(PRIO_PROCESS, (id_t)pid, nice_v) != 0) { g_last_error = (errno == EACCES || errno == EPERM) ? 1314u : rt_errno_to_win32(errno); return 0; }
    return 1;
}

static uint64_t rt_win_get_priority_class(uint64_t h) {
    uint32_t pid = (uint32_t)rt_win_get_process_id(h);
    if (!pid) return 0;
    errno = 0;
    int n = getpriority(PRIO_PROCESS, (id_t)pid);
    if (n == -1 && errno) { g_last_error = rt_errno_to_win32(errno); return 0; }
    if (n >= 15) return 0x40u;
    if (n >= 5) return 0x4000u;
    if (n > -5) return 0x20u;
    if (n > -10) return 0x8000u;
    if (n > -20) return 0x80u;
    return 0x100u;
}

static uint64_t rt_win_query_image_name(uint64_t h, uint32_t flags, char *out, size_t cap) {
    char host[2048];
    if (rt_is_self_process(h)) {
        pthread_once(&g_host_exe_once, rt_find_host_exe);
        snprintf(host, sizeof(host), "%s", g_host_exe);
    } else {
        pthread_mutex_lock(&g_ko_mu);
        RtKObj *o = rt_proc_get_locked(h);
        RtProcExt *x = o ? (RtProcExt*)o->ext : NULL;
        if (x) snprintf(host, sizeof(host), "%s", x->image);
        pthread_mutex_unlock(&g_ko_mu);
        if (!x) { g_last_error = o ? 5u : 6u; return 0; }
    }
    if (flags & 1u) { /* PROCESS_NAME_NATIVE */
        snprintf(out, cap, "\\Device\\HarddiskVolume1%s", host);
        for (char *p = out; *p; p++) if (*p == '/') *p = '\\';
        return 1;
    }
    if (!rt_host_to_win_path(host, out, cap)) { g_last_error = 122; return 0; }
    return 1;
}

/* ReadProcessMemory / WriteProcessMemory on this process: copy through a pipe so a bad address
   fails with ERROR_PARTIAL_COPY instead of crashing. Other processes: ERROR_ACCESS_DENIED. */
static uint64_t rt_win_rw_process_memory(uint64_t h, uint8_t *dst, const uint8_t *src, size_t n, size_t *done_out) {
    if (done_out) *done_out = 0;
    if (!rt_is_self_process(h)) { g_last_error = 5; return 0; }
    int p[2];
    if (pipe(p) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    fcntl(p[0], F_SETFL, O_NONBLOCK); fcntl(p[1], F_SETFL, O_NONBLOCK);
    size_t done = 0;
    bool ok = true;
    while (done < n) {
        size_t chunk = n - done > 4096 ? 4096 : n - done;
        ssize_t w = write(p[1], src + done, chunk);
        if (w <= 0) { ok = false; break; }
        ssize_t r = read(p[0], dst + done, (size_t)w);
        if (r != w) { char sink[4096]; while (read(p[0], sink, sizeof(sink)) > 0) {} ok = false; break; }
        done += (size_t)w;
    }
    close(p[0]); close(p[1]);
    if (done_out) *done_out = done;
    if (!ok) { g_last_error = 299; return 0; } /* ERROR_PARTIAL_COPY */
    return 1;
}

/* CTRL_C_EVENT / CTRL_BREAK_EVENT. Group 0 reaches this process's children (this process's own
   console handler is not modeled); a nonzero group must be a running child this process started
   with CREATE_NEW_PROCESS_GROUP, so no unrelated job or shell is signalled. */
static uint64_t rt_win_generate_ctrl_event(uint32_t ev, uint32_t group) {
    if (ev > 1) { g_last_error = 87; return 0; }
    int sig = ev == 0 ? SIGINT : SIGQUIT;
    pthread_mutex_lock(&g_ko_mu);
    if (group != 0) {
        bool found = false;
        for (size_t i = 0; i < RT_MAX_KOBJS && !found; i++) {
            RtKObj *o = &g_kobjs[i];
            RtProcExt *x = (o->type == RT_KO_PROCESS && !o->foreign && !o->signaled && o->pid > 0) ? (RtProcExt*)o->ext : NULL;
            if (x && x->new_group && (uint32_t)o->pid == group) found = true;
        }
        int rc = found ? kill(-(pid_t)group, sig) : -1;
        pthread_mutex_unlock(&g_ko_mu);
        if (rc != 0) { g_last_error = 87; return 0; }
        return 1;
    }
    for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
        RtKObj *o = &g_kobjs[i];
        if (o->type == RT_KO_PROCESS && !o->foreign && o->pid > 0 && o->pid != (int)getpid() && !o->signaled) kill(o->pid, sig);
    }
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

/* --- Suspended children: the primary thread's suspend count --- */
/* SuspendThread (suspend) or ResumeThread on the primary thread handle of a child, which names
   the process object. Returns the previous suspend count, -1 on failure (g_last_error set), or
   -2 when `h` is not a child's primary thread. The first resume of a child created suspended
   lets it start (rt_suspended_start); later ones send SIGCONT after a SIGSTOP. */
static int64_t rt_proc_suspend_resume_any(uint64_t h, bool suspend, bool thread_handle) {
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_proc_get_locked(h);
    if (o && thread_handle && g_khandle_kind[RT_KH_SLOT(h)] != RT_KH_KIND_PRIMARY_THREAD) o = NULL; /* a process handle */
    RtProcExt *x = o ? (RtProcExt*)o->ext : NULL;
    if (!o || o->pid == (int)getpid()) { pthread_mutex_unlock(&g_ko_mu); return -2; }
    if (o->signaled) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 5; return -1; } /* ended */
    if (!x) { /* OpenProcess of a process we didn't start: no count to keep */
        int rc = kill(o->pid, suspend ? SIGSTOP : SIGCONT);
        pthread_mutex_unlock(&g_ko_mu);
        if (rc != 0) { g_last_error = errno == EPERM ? 5u : 6u; return -1; }
        return 0;
    }
    int64_t prev = x->suspend_count;
    if (suspend) {
        if (x->suspend_count >= 127u) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 156; return -1; } /* ERROR_SIGNAL_REFUSED: MAXIMUM_SUSPEND_COUNT */
        if (x->suspend_count == 0 && x->resume_fd < 0 && kill(o->pid, SIGSTOP) != 0) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 5; return -1; }
        x->suspend_count++;
    } else if (x->suspend_count > 0 && --x->suspend_count == 0) {
        if (x->resume_fd >= 0) {
            char go = 1;
            ssize_t w;
            while ((w = write(x->resume_fd, &go, 1)) < 0 && errno == EINTR) {}
            close(x->resume_fd);
            x->resume_fd = -1;
        } else {
            kill(o->pid, SIGCONT);
        }
    }
    pthread_mutex_unlock(&g_ko_mu);
    return prev;
}

static int64_t rt_proc_suspend_resume(uint64_t h, bool suspend) { return rt_proc_suspend_resume_any(h, suspend, true); }

/* NtSuspendProcess / NtResumeProcess: every thread's count goes up or down by one, which for a
   native child is its primary thread's. This process can't suspend itself here. */
static uint32_t rt_nt_suspend_resume_process(uint64_t h, bool suspend) {
    if (rt_is_self_process(h)) return 0xC00000BBu; /* STATUS_NOT_SUPPORTED */
    if (!(rt_ko_handle_access(h) & 0x800u)) return 0xC0000022u; /* PROCESS_SUSPEND_RESUME not granted */
    int64_t r = rt_proc_suspend_resume_any(h, suspend, false);
    if (r == -2) return 0xC0000008u; /* STATUS_INVALID_HANDLE */
    if (r < 0) return g_last_error == 5 ? 0xC000010Au : 0xC0000008u; /* STATUS_PROCESS_IS_TERMINATING */
    return 0;
}

/* --- Job objects ---
   A job lists the child processes assigned to it, keeps their accounting, honors the limits that
   have a POSIX equivalent and posts its notifications to an associated completion port. Each
   member holds a reference to its job and the job one to each member, so neither goes away
   while the other needs it. This process can join a job too (AssignProcessToJobObject with
   GetCurrentProcess, as build tools do so that their children end with them): then the children
   it starts afterwards join that job, as on Windows.
   shortcut: a member's own children don't join the job, because a native process's children
   can't be followed from here; TerminateJobObject and JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE end only
   the processes assigned to the job and the children this process started into it. Follow the
   process tree (a process group per job) if an app depends on that. */
typedef struct {
    uint32_t limit_flags, active_limit, priority_class;
    RtKObj *port;           /* JobObjectAssociateCompletionPortInformation, with a reference */
    uint64_t key;
    RtKObj **procs;         /* assigned children, each with a reference */
    size_t n, cap;
    bool has_self;          /* this process is in the job */
    uint32_t total, limit_kills;
    uint64_t self_user_100ns, self_kernel_100ns;
    uint64_t ended_user_100ns, ended_kernel_100ns; /* of the members that ended and left the list */
    uint64_t id;
} RtJob;
static uint64_t g_job_next_id = 1;

#define RT_JOB_MSG_ACTIVE_PROCESS_ZERO 4u
#define RT_JOB_MSG_ACTIVE_PROCESS_LIMIT 3u
#define RT_JOB_MSG_NEW_PROCESS 6u
#define RT_JOB_MSG_EXIT_PROCESS 7u
#define RT_JOB_MSG_ABNORMAL_EXIT_PROCESS 8u
#define RT_JOB_LIMIT_ACTIVE_PROCESS 0x8u
#define RT_JOB_LIMIT_AFFINITY 0x10u
#define RT_JOB_LIMIT_PRIORITY_CLASS 0x20u
#define RT_JOB_LIMIT_PRESERVE_JOB_TIME 0x40u
#define RT_JOB_LIMIT_DIE_ON_UNHANDLED_EXCEPTION 0x400u
#define RT_JOB_LIMIT_BREAKAWAY_OK 0x800u
#define RT_JOB_LIMIT_SILENT_BREAKAWAY_OK 0x1000u
#define RT_JOB_LIMIT_KILL_ON_JOB_CLOSE 0x2000u
/* The limits that can be honored: the others (working set, CPU time, memory, scheduling class,
   CPU subsets) have no way to be applied to another process on macOS. */
#define RT_JOB_LIMITS_HONORED (RT_JOB_LIMIT_ACTIVE_PROCESS | RT_JOB_LIMIT_AFFINITY | RT_JOB_LIMIT_PRIORITY_CLASS \
    | RT_JOB_LIMIT_PRESERVE_JOB_TIME | RT_JOB_LIMIT_DIE_ON_UNHANDLED_EXCEPTION | RT_JOB_LIMIT_BREAKAWAY_OK \
    | RT_JOB_LIMIT_SILENT_BREAKAWAY_OK | RT_JOB_LIMIT_KILL_ON_JOB_CLOSE)
#ifdef RT_ARCH_X86
#define RT_JOB_PTR 4u
#else
#define RT_JOB_PTR 8u
#endif

static void rt_job_free(void *p) { /* with g_ko_mu held, from rt_ko_unref_locked */
    RtJob *j = (RtJob*)p;
    for (size_t i = 0; i < j->n; i++) rt_ko_unref_locked(j->procs[i]);
    if (j->port) rt_ko_unref_locked(j->port);
    free(j->procs);
    free(j);
}

static RtJob *rt_job_get_locked(uint64_t h, RtKObj **obj) {
    RtKObj *o = rt_ko_get_locked(h);
    if (!o || o->type != RT_KO_JOB) return NULL;
    if (obj) *obj = o;
    return (RtJob*)o->ext;
}

static uint32_t rt_job_active_locked(RtJob *j) {
    uint32_t n = j->has_self ? 1u : 0u;
    for (size_t i = 0; i < j->n; i++) if (!j->procs[i]->signaled) n++;
    return n;
}

static void rt_job_post_locked(RtJob *j, uint32_t msg, uint64_t pid) {
    if (j->port && j->port->type == RT_KO_IOCP) rt_iocp_push_locked(j->port, j->key, pid, 0, msg);
}

static void rt_job_member_exited_locked(RtKObj *proc, RtProcExt *x, bool abnormal) {
    RtKObj *jo = x->job;
    RtJob *j = (RtJob*)jo->ext;
    x->job = NULL;
    /* The ended member's times stay in the job's totals, and the job lets go of it, so a job
       that runs many commands doesn't keep every one of them. */
    j->ended_user_100ns += x->user_100ns;
    j->ended_kernel_100ns += x->kernel_100ns;
    for (size_t i = 0; i < j->n; i++) {
        if (j->procs[i] == proc) { j->procs[i] = j->procs[--j->n]; rt_ko_unref_locked(proc); break; }
    }
    rt_job_post_locked(j, abnormal ? RT_JOB_MSG_ABNORMAL_EXIT_PROCESS : RT_JOB_MSG_EXIT_PROCESS, (uint64_t)(uint32_t)proc->pid);
    if (rt_job_active_locked(j) == 0) rt_job_post_locked(j, RT_JOB_MSG_ACTIVE_PROCESS_ZERO, 0);
    rt_ko_unref_locked(jo); /* the member's reference */
}

/* CPU times of a running child, in 100 ns units. */
static void rt_proc_live_times(int pid, uint64_t *user, uint64_t *kern) {
    *user = 0; *kern = 0;
#ifdef __APPLE__
    struct rusage_info_v0 ri;
    if (proc_pid_rusage(pid, RUSAGE_INFO_V0, (rusage_info_t *)&ri) == 0) {
        /* rusage_info times are in Mach absolute time units */
        mach_timebase_info_data_t timebase; mach_timebase_info(&timebase);
        *user = ri.ri_user_time * timebase.numer / timebase.denom / 100u;
        *kern = ri.ri_system_time * timebase.numer / timebase.denom / 100u;
    }
#else
    char path[64], buf[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    const char *p = strrchr(buf, ')'); /* the command name may hold spaces */
    unsigned long long ut = 0, st = 0;
    if (!p || sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) != 2) return;
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;
    *user = ut * 10000000ULL / (uint64_t)hz;
    *kern = st * 10000000ULL / (uint64_t)hz;
#endif
}

static void rt_job_terminate_locked(RtJob *j, uint32_t code) {
    for (size_t i = 0; i < j->n; i++) {
        RtKObj *o = j->procs[i];
        RtProcExt *x = (RtProcExt*)o->ext;
        if (o->signaled || o->pid <= 0) continue;
        if (x && !x->terminated) { x->terminated = true; x->term_code = code; }
        kill(o->pid, SIGKILL);
    }
}

/* The last handle to a job closed: with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE its processes end,
   this one too when it is a member (returns true then). */
static bool rt_job_closed(RtKObj *o) {
    RtJob *j = (RtJob*)o->ext;
    if (!j || !(j->limit_flags & RT_JOB_LIMIT_KILL_ON_JOB_CLOSE)) return false;
    rt_job_terminate_locked(j, 0);
    return j->has_self;
}

/* This process is ending, which closes its handles: the kill-on-close jobs end their processes. */
/* Runs from ExitProcess and the other paths that skip atexit (rt_run_exit_hook) and, through
   atexit, when main returns or exit() is called. */
static void rt_job_process_exit(void) {
    /* This also runs on a fatal signal, maybe in a thread that holds the lock: wait for it a
       little, and leave the jobs alone rather than walk them while another thread changes them.
       shortcut: then their members keep running; give the jobs a lock-free member list if a
       crash with the lock held has to end them too. */
    bool locked = false;
    for (int i = 0; i < 100 && !locked; i++) {
        locked = pthread_mutex_trylock(&g_ko_mu) == 0;
        if (!locked) usleep(1000);
    }
    if (!locked) return;
    for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
        if (g_kobjs[i].type == RT_KO_JOB && g_kobjs[i].ext) rt_job_closed(&g_kobjs[i]);
    }
    pthread_mutex_unlock(&g_ko_mu);
}

static uint64_t rt_win_create_job_object(const char *name) {
    RtJob *j = (RtJob*)calloc(1, sizeof(RtJob));
    if (!j) { g_last_error = 8; return 0; }
    RtKObj *o = NULL;
    bool existed = false;
    uint64_t h = rt_ko_create(RT_KO_JOB, name, &o, &existed);
    if (!h || existed) { free(j); return h; }
    pthread_mutex_lock(&g_ko_mu);
    j->id = g_job_next_id++;
    o->ext = j; o->ext_free = rt_job_free;
    pthread_mutex_unlock(&g_ko_mu);
    g_last_error = 0;
    return h;
}

/* Adds child process object `p` to job `jo` (both locked). Returns 0 or the Win32 error. */
static uint32_t rt_job_add_locked(RtKObj *jo, RtKObj *p) {
    RtJob *j = (RtJob*)jo->ext;
    RtProcExt *x = (RtProcExt*)p->ext;
    if (!x) return 5; /* a process this one didn't start can't be followed */
    if (x->job == jo) return 0;
    if (x->job) return 5; /* shortcut: no nested jobs; a process belongs to one job */
    if (p->signaled) return 5;
    if ((j->limit_flags & RT_JOB_LIMIT_ACTIVE_PROCESS) && rt_job_active_locked(j) >= j->active_limit) {
        x->terminated = true; x->term_code = 1816;
        kill(p->pid, SIGKILL);
        j->limit_kills++;
        rt_job_post_locked(j, RT_JOB_MSG_ACTIVE_PROCESS_LIMIT, 0);
        return 1816; /* ERROR_NOT_ENOUGH_QUOTA: the process is ended, as on Windows */
    }
    if (j->n == j->cap) {
        size_t cap = j->cap ? j->cap * 2 : 8;
        RtKObj **np = (RtKObj**)realloc(j->procs, cap * sizeof(RtKObj*));
        if (!np) return 8;
        j->procs = np; j->cap = cap;
    }
    if ((j->limit_flags & RT_JOB_LIMIT_PRIORITY_CLASS) && setpriority(PRIO_PROCESS, (id_t)p->pid, rt_class_to_nice(j->priority_class)) != 0)
        return 1314; /* ERROR_PRIVILEGE_NOT_HELD: the job's priority can't be applied */
    j->procs[j->n++] = p;
    p->refs++;
    x->job = jo;
    x->job_id = j->id;
    jo->refs++;
    j->total++;
    rt_job_post_locked(j, RT_JOB_MSG_NEW_PROCESS, (uint64_t)(uint32_t)p->pid);
    return 0;
}

static uint64_t rt_win_assign_process_to_job(uint64_t hjob, uint64_t hproc) {
    bool self_proc = rt_is_self_process(hproc);
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *jo = NULL;
    RtJob *j = rt_job_get_locked(hjob, &jo);
    if (!j) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    uint32_t err = 0;
    if (self_proc) {
        bool elsewhere = false;
        for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
            RtJob *o = (g_kobjs[i].type == RT_KO_JOB) ? (RtJob*)g_kobjs[i].ext : NULL;
            if (o && o != j && o->has_self) elsewhere = true;
        }
        if (elsewhere) err = 5;
        else if (!j->has_self) {
            if ((j->limit_flags & RT_JOB_LIMIT_ACTIVE_PROCESS) && rt_job_active_locked(j) >= j->active_limit) err = 1816;
            else {
                struct rusage ru; getrusage(RUSAGE_SELF, &ru);
                j->self_user_100ns = rt_tv_to_100ns(ru.ru_utime); /* the job counts the time from here on */
                j->self_kernel_100ns = rt_tv_to_100ns(ru.ru_stime);
                j->has_self = true; j->total++;
                jo->refs++; /* this process's membership */
                rt_job_post_locked(j, RT_JOB_MSG_NEW_PROCESS, (uint64_t)(uint32_t)getpid());
            }
        }
    } else {
        RtKObj *p = rt_proc_get_locked(hproc);
        err = p ? rt_job_add_locked(jo, p) : 6;
    }
    pthread_mutex_unlock(&g_ko_mu);
    if (err) { g_last_error = err; return 0; }
    return 1;
}

/* The job this process belongs to (locked), or NULL. */
static RtKObj *rt_job_of_self_locked(void) {
    for (size_t i = 0; i < RT_MAX_KOBJS; i++) {
        if (g_kobjs[i].type == RT_KO_JOB && g_kobjs[i].ext && ((RtJob*)g_kobjs[i].ext)->has_self) return &g_kobjs[i];
    }
    return NULL;
}

static bool rt_job_child_breaks_away(uint32_t lf, uint32_t flags) {
    return (lf & RT_JOB_LIMIT_SILENT_BREAKAWAY_OK) || ((flags & 0x01000000u) && (lf & RT_JOB_LIMIT_BREAKAWAY_OK));
}

/* Before a child of this process starts: CREATE_BREAKAWAY_FROM_JOB needs a breakaway limit, and
   a child that will join a job whose active process limit is reached isn't started at all
   (ERROR_NOT_ENOUGH_QUOTA). */
static uint32_t rt_job_check_new_child(uint32_t flags) {
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *jo = rt_job_of_self_locked();
    RtJob *j = jo ? (RtJob*)jo->ext : NULL;
    uint32_t err = 0;
    if (j && (flags & 0x01000000u) && !(j->limit_flags & (RT_JOB_LIMIT_BREAKAWAY_OK | RT_JOB_LIMIT_SILENT_BREAKAWAY_OK))) err = 5;
    else if (j && !rt_job_child_breaks_away(j->limit_flags, flags) && (j->limit_flags & RT_JOB_LIMIT_ACTIVE_PROCESS)
             && rt_job_active_locked(j) >= j->active_limit) err = 1816;
    pthread_mutex_unlock(&g_ko_mu);
    return err;
}

/* A child this process started joins this process's job, unless it broke away (locked). */
static void rt_job_adopt_locked(RtKObj *p, uint32_t flags) {
    RtKObj *jo = rt_job_of_self_locked();
    if (jo && !rt_job_child_breaks_away(((RtJob*)jo->ext)->limit_flags, flags)) rt_job_add_locked(jo, p);
}

static uint64_t rt_win_terminate_job(uint64_t hjob, uint32_t code) {
    if (!(rt_ko_handle_access(hjob) & 0x8u)) { g_last_error = 5; return 0; } /* JOB_OBJECT_TERMINATE */
    pthread_mutex_lock(&g_ko_mu);
    RtJob *j = rt_job_get_locked(hjob, NULL);
    if (!j) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    rt_job_terminate_locked(j, code);
    bool self = j->has_self;
    pthread_mutex_unlock(&g_ko_mu);
    if (self) { rt_run_exit_hook(); _exit((int)code); } /* this process is a member too */
    return 1;
}

static uint64_t rt_win_is_process_in_job(uint64_t hproc, uint64_t hjob, uint32_t *result) {
    if (!result) { g_last_error = 87; return 0; }
    bool self_proc = rt_is_self_process(hproc);
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *want = NULL;
    if (hjob && !rt_job_get_locked(hjob, &want)) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    RtKObj *in = NULL;
    if (self_proc) in = rt_job_of_self_locked();
    else {
        RtKObj *p = rt_proc_get_locked(hproc);
        if (!p) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
        /* A process stays in its job after it ended, as on Windows. */
        RtProcExt *x = (RtProcExt*)p->ext;
        uint64_t id = x ? x->job_id : 0;
        *result = want ? (id != 0 && id == ((RtJob*)want->ext)->id) : (id != 0);
        pthread_mutex_unlock(&g_ko_mu);
        return 1;
    }
    *result = want ? (in == want) : (in != NULL);
    pthread_mutex_unlock(&g_ko_mu);
    return 1;
}

static void rt_put_u32(uint8_t *b, size_t off, uint32_t v) { memcpy(b + off, &v, 4); }
static void rt_put_u64(uint8_t *b, size_t off, uint64_t v) { memcpy(b + off, &v, 8); }
static void rt_put_uptr(uint8_t *b, size_t off, uint64_t v) {
    if (RT_JOB_PTR == 4u) rt_put_u32(b, off, (uint32_t)v); else rt_put_u64(b, off, v);
}
static uint64_t rt_get_uptr(const uint8_t *b, size_t off) {
    if (RT_JOB_PTR == 4u) { uint32_t v; memcpy(&v, b + off, 4); return v; }
    uint64_t v; memcpy(&v, b + off, 8); return v;
}

/* JOBOBJECT_BASIC_LIMIT_INFORMATION: its size and field offsets depend on the pointer size. */
#define RT_JBL_SIZE (RT_JOB_PTR == 4u ? 48u : 64u)
#define RT_JBL_FLAGS 16u
#define RT_JBL_MINWS (RT_JOB_PTR == 4u ? 20u : 24u)
#define RT_JBL_MAXWS (RT_JOB_PTR == 4u ? 24u : 32u)
#define RT_JBL_ACTIVE (RT_JOB_PTR == 4u ? 28u : 40u)
#define RT_JBL_AFFINITY (RT_JOB_PTR == 4u ? 32u : 48u)
#define RT_JBL_PRIORITY (RT_JOB_PTR == 4u ? 36u : 56u)
#define RT_JBL_SCHED (RT_JOB_PTR == 4u ? 40u : 60u)
/* JOBOBJECT_EXTENDED_LIMIT_INFORMATION: the basic limits, IO_COUNTERS and four SIZE_T limits. */
#define RT_JEL_SIZE (RT_JBL_SIZE + 48u + 4u * RT_JOB_PTR)

static uint64_t rt_win_query_job(uint64_t hjob, uint32_t cls, uint8_t *info, uint32_t len, uint32_t *ret_len) {
    if (!(rt_ko_handle_access(hjob) & 0x4u)) { g_last_error = 5; return 0; } /* JOB_OBJECT_QUERY */
    pthread_mutex_lock(&g_ko_mu);
    RtJob *j = NULL;
    if (hjob == 0) { RtKObj *jo = rt_job_of_self_locked(); j = jo ? (RtJob*)jo->ext : NULL; }
    else j = rt_job_get_locked(hjob, NULL);
    if (!j) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    uint32_t need = 0, err = 0;
    switch (cls) {
    case 1: need = 48; break;                       /* JobObjectBasicAccountingInformation */
    case 2: need = RT_JBL_SIZE; break;              /* JobObjectBasicLimitInformation */
    case 3: need = 8 + RT_JOB_PTR; break;           /* JobObjectBasicProcessIdList, at least one entry */
    case 8: need = 96; break;                       /* JobObjectBasicAndIoAccountingInformation */
    case 9: need = RT_JEL_SIZE; break;              /* JobObjectExtendedLimitInformation */
    case 7: need = 2 * RT_JOB_PTR; break;           /* JobObjectAssociateCompletionPortInformation */
    default: err = 87;
    }
    if (!err && (!info || len < need)) err = 24; /* ERROR_BAD_LENGTH */
    if (cls == 7 && !err) err = 87; /* write-only class */
    if (err) { pthread_mutex_unlock(&g_ko_mu); g_last_error = err; return 0; }
    memset(info, 0, cls == 3 ? 8 : need);
    if (cls == 1 || cls == 8) {
        uint64_t user = j->ended_user_100ns, kern = j->ended_kernel_100ns;
        for (size_t i = 0; i < j->n; i++) {
            RtKObj *o = j->procs[i];
            RtProcExt *x = (RtProcExt*)o->ext;
            if (!x) continue;
            if (o->signaled) { user += x->user_100ns; kern += x->kernel_100ns; }
            else { uint64_t u, k; rt_proc_live_times(o->pid, &u, &k); user += u; kern += k; }
        }
        if (j->has_self) {
            struct rusage ru; getrusage(RUSAGE_SELF, &ru);
            uint64_t u = rt_tv_to_100ns(ru.ru_utime), k = rt_tv_to_100ns(ru.ru_stime);
            user += u > j->self_user_100ns ? u - j->self_user_100ns : 0;
            kern += k > j->self_kernel_100ns ? k - j->self_kernel_100ns : 0;
        }
        rt_put_u64(info, 0, user);                        /* TotalUserTime */
        rt_put_u64(info, 8, kern);                        /* TotalKernelTime */
        rt_put_u64(info, 16, user);                       /* ThisPeriodTotalUserTime */
        rt_put_u64(info, 24, kern);                       /* ThisPeriodTotalKernelTime */
        rt_put_u32(info, 36, j->total);                   /* TotalProcesses (page faults stay 0) */
        rt_put_u32(info, 40, rt_job_active_locked(j));    /* ActiveProcesses */
        rt_put_u32(info, 44, j->limit_kills);             /* TotalTerminatedProcesses */
    } else if (cls == 2 || cls == 9) {
        rt_put_u32(info, RT_JBL_FLAGS, j->limit_flags);
        rt_put_u32(info, RT_JBL_ACTIVE, j->active_limit);
        if (j->limit_flags & RT_JOB_LIMIT_AFFINITY) rt_put_uptr(info, RT_JBL_AFFINITY, rt_full_affinity());
        rt_put_u32(info, RT_JBL_PRIORITY, j->priority_class);
        rt_put_u32(info, RT_JBL_SCHED, 5); /* the default scheduling class */
    } else if (cls == 3) {
        uint32_t n = (uint32_t)j->n + (j->has_self ? 1u : 0u), fit = (len - 8) / RT_JOB_PTR, put = 0;
        rt_put_u32(info, 0, n);
        if (j->has_self && put < fit) { rt_put_uptr(info, 8 + RT_JOB_PTR * put, (uint64_t)(uint32_t)getpid()); put++; }
        for (size_t i = 0; i < j->n && put < fit; i++) { rt_put_uptr(info, 8 + RT_JOB_PTR * put, (uint64_t)(uint32_t)j->procs[i]->pid); put++; }
        rt_put_u32(info, 4, put);
        need = 8 + RT_JOB_PTR * put;
        if (put < n) err = 234; /* ERROR_MORE_DATA */
    }
    pthread_mutex_unlock(&g_ko_mu);
    if (ret_len) *ret_len = need;
    if (err) { g_last_error = err; return 0; }
    return 1;
}

/* SetInformationJobObject. Limits that can't be applied fail with ERROR_NOT_SUPPORTED instead of
   being accepted and ignored, so a program that depends on one learns that it isn't there. */
static uint64_t rt_win_set_job(uint64_t hjob, uint32_t cls, const uint8_t *info, uint32_t len) {
    if (!(rt_ko_handle_access(hjob) & 0x10u)) { g_last_error = 5; return 0; } /* JOB_OBJECT_SET_ATTRIBUTES */
    uint32_t need = cls == 2 ? RT_JBL_SIZE : cls == 9 ? RT_JEL_SIZE : cls == 7 ? 2 * RT_JOB_PTR : 0;
    if (!need) { g_last_error = (cls == 4 || cls == 6 || cls == 11 || cls == 15 || cls == 16 || cls == 17) ? 50 : 87; return 0; }
    if (!info || len < need) { g_last_error = 24; return 0; }
    pthread_mutex_lock(&g_ko_mu);
    RtJob *j = rt_job_get_locked(hjob, NULL);
    if (!j) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    uint32_t err = 0;
    if (cls == 7) {
        uint64_t port = rt_get_uptr(info, RT_JOB_PTR);
#ifdef RT_ARCH_X86
        port = (uint64_t)(int64_t)(int32_t)(uint32_t)port; /* handles sign-extend */
#endif
        RtKObj *po = rt_iocp_get_locked(port);
        if (!po) err = 6;
        else if (j->port) err = 87; /* already associated */
        else {
            j->port = po; po->refs++; j->key = rt_get_uptr(info, 0);
            /* The members the job already has are reported to the new port, as on Windows. */
            if (j->has_self) rt_job_post_locked(j, RT_JOB_MSG_NEW_PROCESS, (uint64_t)(uint32_t)getpid());
            for (size_t i = 0; i < j->n; i++) if (!j->procs[i]->signaled) rt_job_post_locked(j, RT_JOB_MSG_NEW_PROCESS, (uint64_t)(uint32_t)j->procs[i]->pid);
        }
    } else {
        /* The extended form only adds memory limits, whose flags are refused like the others. */
        uint32_t flags = 0, active = 0, prio = 0;
        memcpy(&flags, info + RT_JBL_FLAGS, 4);
        memcpy(&active, info + RT_JBL_ACTIVE, 4);
        memcpy(&prio, info + RT_JBL_PRIORITY, 4);
        uint64_t aff = rt_get_uptr(info, RT_JBL_AFFINITY);
        if (flags & ~RT_JOB_LIMITS_HONORED) err = 50;
        else if ((flags & RT_JOB_LIMIT_AFFINITY) && aff != rt_full_affinity()) err = 50; /* no CPU pinning on macOS */
        else if ((flags & RT_JOB_LIMIT_PRIORITY_CLASS) && rt_class_to_nice(prio) == 100) err = 87;
        /* A priority above this process's own needs privileges the host checks per process. */
        else if ((flags & RT_JOB_LIMIT_PRIORITY_CLASS) && rt_class_to_nice(prio) < getpriority(PRIO_PROCESS, 0) && geteuid() != 0) err = 1314;
        else {
            if (flags & RT_JOB_LIMIT_PRIORITY_CLASS) {
                int nv = rt_class_to_nice(prio);
                for (size_t i = 0; i < j->n && !err; i++)
                    if (!j->procs[i]->signaled && setpriority(PRIO_PROCESS, (id_t)j->procs[i]->pid, nv) != 0) err = 1314;
            }
            if (!err) {
                j->limit_flags = flags;
                j->active_limit = (flags & RT_JOB_LIMIT_ACTIVE_PROCESS) ? active : 0;
                j->priority_class = (flags & RT_JOB_LIMIT_PRIORITY_CLASS) ? prio : 0;
            }
        }
    }
    pthread_mutex_unlock(&g_ko_mu);
    if (err) { g_last_error = err; return 0; }
    return 1;
}

__attribute__((constructor)) static void rt_job_glue_init(void) {
    g_rt_job_closed_hook = rt_job_closed;
    g_rt_job_exit_hook = rt_job_process_exit;
    g_rt_proc_thread_hook = rt_proc_suspend_resume;
    atexit(rt_job_process_exit); /* main returning and exit() close the handles too */
}

/* --- Anonymous pipes: socket pairs, marked as Windows pipes --- */
static uint64_t rt_win_create_pipe_ex(uint64_t *r_out, uint64_t *w_out, const uint8_t *sa) {
    if (!r_out || !w_out) { g_last_error = 998; return 0; }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { g_last_error = rt_errno_to_win32(errno); return 0; }
    rt_fd_set_inherit(sv[0], false);
    rt_fd_set_inherit(sv[1], false);
    shutdown(sv[0], SHUT_WR);
    shutdown(sv[1], SHUT_RD);
#ifdef SO_NOSIGPIPE
    int one = 1; setsockopt(sv[1], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    rt_mark_win_pipe(sv[0], true);
    rt_mark_win_pipe(sv[1], true);
    *r_out = RT_HANDLE_FD_OFFSET + (uint64_t)sv[0];
    *w_out = RT_HANDLE_FD_OFFSET + (uint64_t)sv[1];
    uint32_t inherit = 0;
    if (sa) memcpy(&inherit, sa + 16, 4);
    if (inherit) { rt_fd_set_inherit(sv[0], true); rt_fd_set_inherit(sv[1], true); }
    return 1;
}

static void rt_fd_set_async(int fd);
static bool rt_pipe_cancel_io(int fd, const uint8_t *ov, uint64_t tid);
static bool rt_async_read_closer(uint64_t h);

/* --- Anonymous pipes through the NT calls, as Rust's std makes them: NtOpenFile opens the pipe
   file system (\??\PIPE\), NtCreateNamedPipeFile under it with no name creates an unnamed pipe,
   and NtOpenFile relative to that pipe with no name opens its other end. --- */
static const char g_pipefs_tag = 0;
static int g_anon_pipe_peer[4096]; /* the unopened other end of an unnamed pipe, plus 1 */
static pthread_mutex_t g_anon_pipe_mu = PTHREAD_MUTEX_INITIALIZER;

/* OBJECT_ATTRIBUTES: Length, RootDirectory at 8, ObjectName (UNICODE_STRING*) at 16, Attributes
   at 24. The name is converted to UTF-8 in `name` (empty when there is none). */
static bool rt_nt_object_attrs(const uint8_t *oa, uint64_t *root, char *name, size_t cap, uint32_t *attrs) {
    if (!oa) return false;
    uint64_t us = 0; uint32_t a = 0;
    memcpy(root, oa + 8, 8); memcpy(&us, oa + 16, 8); memcpy(&a, oa + 24, 4);
    *attrs = a;
    name[0] = 0;
    if (!us) return true;
    uint16_t len = 0; uint64_t buf = 0;
    memcpy(&len, (const void*)(uintptr_t)us, 2); memcpy(&buf, (const uint8_t*)(uintptr_t)us + 8, 8);
    size_t n = len / 2u;
    if (n == 0) return true;
    if (!buf) return false;
    uint16_t *w = (uint16_t*)malloc((n + 1) * 2);
    if (!w) return false;
    memcpy(w, (const void*)(uintptr_t)buf, n * 2); w[n] = 0;
    bool ok = rt_utf16_to_utf8(w, name, cap);
    free(w);
    return ok;
}

/* Closing an unnamed pipe whose other end was never opened closes that end too. */
static bool rt_anon_pipe_closer(uint64_t h) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || fd >= 4096) return false;
    pthread_mutex_lock(&g_anon_pipe_mu);
    int peer = g_anon_pipe_peer[fd] - 1;
    g_anon_pipe_peer[fd] = 0;
    pthread_mutex_unlock(&g_anon_pipe_mu);
    if (peer >= 0) { rt_mark_win_pipe(peer, false); close(peer); }
    return false;
}

static bool rt_is_pipefs_handle(uint64_t h) {
    pthread_mutex_lock(&g_ko_mu);
    RtKObj *o = rt_ko_get_locked(h);
    bool yes = o && o->type == RT_KO_OTHER && o->ext == (void*)&g_pipefs_tag;
    pthread_mutex_unlock(&g_ko_mu);
    return yes;
}

static void rt_nt_iosb(uint8_t *iosb, uint32_t status, uint64_t info) {
    if (!iosb) return;
    uint64_t st = status;
    memcpy(iosb, &st, 8); memcpy(iosb + 8, &info, 8);
}

/* NtOpenFile. shortcut: only the pipe file system and the other end of an unnamed pipe open here;
   other names fail with STATUS_NOT_SUPPORTED until an app needs NtOpenFile on files. */
static uint32_t rt_nt_open_file(uint64_t *out, const uint8_t *oa, uint8_t *iosb) {
    if (!out || !oa) return 0xC000000Du; /* STATUS_INVALID_PARAMETER */
    uint64_t root = 0; uint32_t attrs = 0; char name[1024];
    if (!rt_nt_object_attrs(oa, &root, name, sizeof(name), &attrs)) return 0xC0000033u; /* OBJECT_NAME_INVALID */
    bool inherit = (attrs & 0x2u) != 0; /* OBJ_INHERIT */
    if (!root && (strcasecmp(name, "\\??\\PIPE\\") == 0 || strcasecmp(name, "\\Device\\NamedPipe\\") == 0)) {
        RtKObj *o = NULL;
        uint64_t h = rt_ko_create(RT_KO_OTHER, NULL, &o, NULL);
        if (!h) return 0xC000009Au; /* STATUS_INSUFFICIENT_RESOURCES */
        pthread_mutex_lock(&g_ko_mu);
        o->ext = (void*)&g_pipefs_tag;
        pthread_mutex_unlock(&g_ko_mu);
        *out = h;
        rt_nt_iosb(iosb, 0, 1); /* FILE_OPENED */
        return 0;
    }
    int fd = root ? rt_handle_to_fd(root) : -1;
    if (fd >= 0 && fd < 4096 && name[0] == 0) {
        pthread_mutex_lock(&g_anon_pipe_mu);
        int peer = g_anon_pipe_peer[fd] - 1;
        g_anon_pipe_peer[fd] = 0;
        pthread_mutex_unlock(&g_anon_pipe_mu);
        if (peer < 0) return 0xC00000ACu; /* STATUS_PIPE_NOT_AVAILABLE */
        rt_fd_set_inherit(peer, inherit);
        *out = RT_HANDLE_FD_OFFSET + (uint64_t)peer;
        rt_nt_iosb(iosb, 0, 1);
        return 0;
    }
    return 0xC00000BBu; /* STATUS_NOT_SUPPORTED */
}

/* NtCreateNamedPipeFile under the pipe file system with no name: an unnamed byte pipe, readable
   or writable from this end as DesiredAccess asks. shortcut: named pipes are made with
   CreateNamedPipe only; this call fails with STATUS_NOT_SUPPORTED for a name. */
static uint32_t rt_nt_create_named_pipe_file(uint64_t *out, uint32_t access, const uint8_t *oa, uint8_t *iosb, uint32_t options) {
    if (!out || !oa) return 0xC000000Du;
    uint64_t root = 0; uint32_t attrs = 0; char name[1024];
    if (!rt_nt_object_attrs(oa, &root, name, sizeof(name), &attrs)) return 0xC0000033u;
    if (!root || name[0] != 0 || !rt_is_pipefs_handle(root)) return 0xC00000BBu;
    bool readable = (access & (0x80000000u | 0x1u)) != 0; /* GENERIC_READ, FILE_READ_DATA */
    uint64_t r = 0, w = 0;
    if (!rt_win_create_pipe_ex(&r, &w, NULL)) return 0xC000009Au;
    int ours = (int)((readable ? r : w) - RT_HANDLE_FD_OFFSET), theirs = (int)((readable ? w : r) - RT_HANDLE_FD_OFFSET);
    if (ours >= 4096 || theirs >= 4096) { rt_win_close_handle(r); rt_win_close_handle(w); return 0xC000009Au; }
    rt_fd_set_inherit(ours, (attrs & 0x2u) != 0);
    rt_register_typed_closer(rt_anon_pipe_closer);
    /* Without FILE_SYNCHRONOUS_IO_ALERT or _NONALERT the handle does overlapped I/O. */
    if (!(options & 0x30u)) rt_fd_set_async(ours);
    pthread_mutex_lock(&g_anon_pipe_mu);
    g_anon_pipe_peer[ours] = theirs + 1;
    pthread_mutex_unlock(&g_anon_pipe_mu);
    *out = RT_HANDLE_FD_OFFSET + (uint64_t)ours;
    rt_nt_iosb(iosb, 0, 2); /* FILE_CREATED */
    return 0;
}

static uint64_t rt_win_peek_pipe(uint64_t h, void *buf, uint32_t size, uint32_t *read_out, uint32_t *avail_out, uint32_t *left_out) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    int avail = 0;
    if (ioctl(fd, FIONREAD, &avail) != 0) avail = 0;
    uint32_t got = 0;
    if (buf && size > 0 && avail > 0) {
        ssize_t n = recv(fd, buf, size, MSG_PEEK | MSG_DONTWAIT);
        if (n < 0) { g_last_error = (errno == ENOTSOCK) ? 50u : rt_errno_to_win32(errno); return 0; }
        got = (uint32_t)n;
    } else if (avail == 0) {
        /* No data: a pipe whose writer closed reports ERROR_BROKEN_PIPE. */
        struct pollfd pf = { fd, POLLIN, 0 };
        if (poll(&pf, 1, 0) > 0 && (pf.revents & (POLLHUP | POLLIN))) {
            char c1;
            ssize_t n = recv(fd, &c1, 1, MSG_PEEK | MSG_DONTWAIT);
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != ENOTSOCK)) { g_last_error = 109; return 0; }
        }
    }
    if (read_out) *read_out = got;
    if (avail_out) *avail_out = (uint32_t)avail;
    if (left_out) *left_out = 0;
    return 1;
}

/* --- Named pipes: \\.\pipe\name is a Unix domain socket in /tmp/rosettost-pipes-<uid> --- */
typedef struct RtPipeServer {
    struct RtPipeServer *next;
    char path[108];
    int listen_fd;
    uint32_t instances, max_instances;
    bool overlapped;
} RtPipeServer;
/* conn_*: an overlapped ConnectNamedPipe still waiting for a client, run by conn_thread.
   Closing the handle or CancelIo(Ex) sets conn_cancel and joins the thread, so the worker is gone
   before the descriptor number can be reused. */
typedef struct {
    RtPipeServer *srv; bool connected;
    bool conn_pending, conn_cancel; pthread_t conn_thread; uint8_t *conn_ov; uint64_t conn_tid;
} RtPipeInst;
static RtPipeServer *g_pipe_servers = NULL;
static RtPipeInst g_pipe_inst[4096];
static pthread_mutex_t g_pipe_mu = PTHREAD_MUTEX_INITIALIZER;

/* Socket path for a pipe name ("\\.\pipe\x"): long names are hashed to fit sun_path. */
static bool rt_pipe_socket_path(const char *win_name, char *out, size_t cap) {
    const char *p = win_name;
    if (!(rt_is_path_sep(p[0]) && rt_is_path_sep(p[1]) && p[2] == '.' && rt_is_path_sep(p[3]) && strncasecmp(p + 4, "pipe", 4) == 0 && rt_is_path_sep(p[8]))) {
        g_last_error = 123; return false; /* ERROR_INVALID_NAME */
    }
    const char *name = p + 9;
    if (!*name) { g_last_error = 123; return false; }
    char dir[64];
    snprintf(dir, sizeof(dir), "/tmp/rosettost-pipes-%u", (unsigned)getuid());
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) { g_last_error = rt_errno_to_win32(errno); return false; }
    struct stat st;
    if (lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) { g_last_error = 5; return false; }
    char clean[256];
    size_t o = 0;
    for (const char *s = name; *s && o + 1 < sizeof(clean); s++) clean[o++] = (*s == '/' || *s == '\\') ? '_' : *s;
    clean[o] = '\0';
    if (strlen(dir) + 1 + o + 1 > 100) {
        uint64_t hsh = 1469598103934665603ULL;
        for (const char *s = name; *s; s++) { hsh ^= (uint8_t)*s; hsh *= 1099511628211ULL; }
        snprintf(out, cap, "%s/h%016llx", dir, (unsigned long long)hsh);
    } else {
        snprintf(out, cap, "%s/%s", dir, clean);
    }
    return true;
}

static int rt_unix_connect(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sun; memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    snprintf(sun.sun_path, sizeof(sun.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr*)&sun, sizeof(sun)) != 0) { int e = errno; close(fd); errno = e; return -1; }
#ifdef SO_NOSIGPIPE
    int one = 1; setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    return fd;
}

static bool rt_close_pipe_instance(uint64_t h);
static bool rt_pipe_cancel_connect(int fd, const uint8_t *ov, uint64_t tid);

static uint64_t rt_win_create_named_pipe(const char *name, uint32_t open_mode, uint32_t pipe_mode, uint32_t max_inst) {
    if (pipe_mode & 4u) { g_last_error = 50; return RT_INVALID_HANDLE; } /* PIPE_TYPE_MESSAGE: no message boundaries on stream sockets */
    if (max_inst == 0 || (max_inst > 254 && max_inst != 255)) { g_last_error = 87; return RT_INVALID_HANDLE; }
    char path[108];
    if (!rt_pipe_socket_path(name, path, sizeof(path))) return RT_INVALID_HANDLE;
    rt_register_typed_closer(rt_close_pipe_instance);
    pthread_mutex_lock(&g_pipe_mu);
    RtPipeServer *srv = g_pipe_servers;
    while (srv && strcmp(srv->path, path) != 0) srv = srv->next;
    if (srv && (open_mode & 0x80000u)) { pthread_mutex_unlock(&g_pipe_mu); g_last_error = 5; return RT_INVALID_HANDLE; } /* FIRST_PIPE_INSTANCE */
    if (srv && srv->max_instances != 255 && srv->instances >= srv->max_instances) { pthread_mutex_unlock(&g_pipe_mu); g_last_error = 231; return RT_INVALID_HANDLE; }
    if (!srv) {
        int probe = rt_unix_connect(path);
        if (probe >= 0) { close(probe); pthread_mutex_unlock(&g_pipe_mu); g_last_error = 5; return RT_INVALID_HANDLE; } /* served by another process */
        unlink(path); /* a stale socket left by a process that ended */
        int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un sun; memset(&sun, 0, sizeof(sun));
        sun.sun_family = AF_UNIX;
        snprintf(sun.sun_path, sizeof(sun.sun_path), "%s", path);
        if (lfd < 0 || bind(lfd, (struct sockaddr*)&sun, sizeof(sun)) != 0 || listen(lfd, 16) != 0) {
            int e = errno; if (lfd >= 0) close(lfd);
            pthread_mutex_unlock(&g_pipe_mu); g_last_error = rt_errno_to_win32(e); return RT_INVALID_HANDLE;
        }
        fcntl(lfd, F_SETFD, FD_CLOEXEC);
        /* Every instance shares this listener, so accepts poll first and retry when another
           instance took the client. */
        int lfl = fcntl(lfd, F_GETFL);
        if (lfl >= 0) fcntl(lfd, F_SETFL, lfl | O_NONBLOCK);
        srv = (RtPipeServer*)calloc(1, sizeof(RtPipeServer));
        snprintf(srv->path, sizeof(srv->path), "%s", path);
        srv->listen_fd = lfd;
        srv->max_instances = max_inst;
        srv->next = g_pipe_servers;
        g_pipe_servers = srv;
    }
    int fd = fcntl(srv->listen_fd, F_DUPFD_CLOEXEC, 0);
    if (fd < 0 || fd >= 4096) { if (fd >= 0) close(fd); pthread_mutex_unlock(&g_pipe_mu); g_last_error = 4; return RT_INVALID_HANDLE; }
    srv->instances++;
    srv->overlapped = (open_mode & 0x40000000u) != 0;
    if (srv->overlapped) rt_fd_set_async(fd);
    g_pipe_inst[fd].srv = srv;
    g_pipe_inst[fd].connected = false;
    g_pipe_inst[fd].conn_pending = false;
    g_pipe_inst[fd].conn_cancel = false;
    rt_mark_win_pipe(fd, true);
    g_rt_cancel_io_hook = rt_pipe_cancel_io;
    pthread_mutex_unlock(&g_pipe_mu);
    g_last_error = 0;
    return RT_HANDLE_FD_OFFSET + (uint64_t)fd;
}

/* Cancels the pending overlapped connect on `fd` (only the one using `ov` when it is set, only
   one issued by thread `tid` when that is nonzero) and returns once it has completed. */
static bool rt_pipe_cancel_connect(int fd, const uint8_t *ov, uint64_t tid) {
    if (fd < 0 || fd >= 4096) return false;
    pthread_mutex_lock(&g_pipe_mu);
    RtPipeInst *in = &g_pipe_inst[fd];
    if (!in->srv || !in->conn_pending || in->conn_cancel || (ov && in->conn_ov != ov) || (tid && in->conn_tid != tid)) {
        pthread_mutex_unlock(&g_pipe_mu);
        return false;
    }
    in->conn_cancel = true;
    pthread_t t = in->conn_thread;
    pthread_mutex_unlock(&g_pipe_mu);
    pthread_join(t, NULL);
    pthread_mutex_lock(&g_pipe_mu);
    in->conn_cancel = false;
    pthread_mutex_unlock(&g_pipe_mu);
    return true;
}

static bool rt_close_pipe_instance(uint64_t h) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0 || fd >= 4096) return false;
    pthread_mutex_lock(&g_pipe_mu);
    RtPipeServer *srv = g_pipe_inst[fd].srv;
    if (!srv) { pthread_mutex_unlock(&g_pipe_mu); return false; }
    /* A pending connect completes with STATUS_CANCELLED before the descriptor goes away. */
    while (g_pipe_inst[fd].conn_pending || g_pipe_inst[fd].conn_cancel) {
        pthread_mutex_unlock(&g_pipe_mu);
        if (!rt_pipe_cancel_connect(fd, NULL, 0)) rt_win_sleep(1);
        pthread_mutex_lock(&g_pipe_mu);
    }
    srv = g_pipe_inst[fd].srv;
    if (!srv) { pthread_mutex_unlock(&g_pipe_mu); return false; }
    pthread_mutex_unlock(&g_pipe_mu);
    rt_async_read_closer(h); /* a pending read ends before the descriptor goes away */
    pthread_mutex_lock(&g_pipe_mu);
    if (g_pipe_inst[fd].srv != srv) { pthread_mutex_unlock(&g_pipe_mu); return false; }
    g_pipe_inst[fd].srv = NULL;
    rt_mark_win_pipe(fd, false);
    rt_fd_iocp_forget(fd);
    close(fd);
    if (--srv->instances == 0) {
        close(srv->listen_fd);
        unlink(srv->path);
        RtPipeServer **pp = &g_pipe_servers;
        while (*pp && *pp != srv) pp = &(*pp)->next;
        if (*pp) *pp = srv->next;
        free(srv);
    }
    pthread_mutex_unlock(&g_pipe_mu);
    return true;
}

/* Accept a client into the instance descriptor in place, so the handle value stays the same.
   An overlapped connect (`async`) checks conn_cancel between polls and gives
   ERROR_OPERATION_ABORTED once it is set. */
static uint32_t rt_pipe_accept_into(int fd, bool async) {
    int c;
    for (;;) {
        if (async) {
            pthread_mutex_lock(&g_pipe_mu);
            bool cancel = g_pipe_inst[fd].conn_cancel;
            pthread_mutex_unlock(&g_pipe_mu);
            if (cancel) return 995;
        }
        struct pollfd p = { fd, POLLIN, 0 };
        int r = poll(&p, 1, async ? 20 : -1);
        if (r < 0 && errno != EINTR) return rt_errno_to_win32(errno);
        if (r <= 0) continue;
        c = accept(fd, NULL, NULL);
        if (c >= 0) break;
        if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK && errno != ECONNABORTED) return rt_errno_to_win32(errno);
    }
    int cfl = fcntl(c, F_GETFL); /* BSD accept copies O_NONBLOCK from the listener */
    if (cfl >= 0) fcntl(c, F_SETFL, cfl & ~O_NONBLOCK);
#ifdef SO_NOSIGPIPE
    int one = 1; setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    pthread_mutex_lock(&g_pipe_mu);
    bool still = g_pipe_inst[fd].srv != NULL;
    if (still) {
        bool keep = rt_fd_inheritable(fd);
        dup2(c, fd); /* clears close-on-exec: put the handle's inherit flag back */
        rt_fd_set_inherit(fd, keep);
        g_pipe_inst[fd].connected = true;
    }
    pthread_mutex_unlock(&g_pipe_mu);
    close(c);
    return still ? 0u : 6u;
}

/* The OVERLAPPED an overlapped connect completes. x86 guests pass their own 20-byte one
   (Internal at +0, InternalHigh at +4, hEvent at +16), which outlives the call, unlike a
   converted copy would. */
#ifdef RT_ARCH_X86
#define RT_OV_SET_STATUS(ov, st) __atomic_store_n((uint32_t*)(void*)(ov), (uint32_t)(st), __ATOMIC_RELEASE)
#define RT_OV_SET_INFO(ov, n) do { uint32_t _n = (uint32_t)(n); memcpy((ov) + 4, &_n, 4); } while (0)
#define RT_OV_EVENT(ov) ((uint64_t)(int64_t)(int32_t)rd32((uint64_t)(uintptr_t)(ov) + 16))
#else
#define RT_OV_SET_STATUS(ov, st) __atomic_store_n((uint64_t*)(void*)(ov), (uint64_t)(st), __ATOMIC_RELEASE)
#define RT_OV_SET_INFO(ov, n) do { uint64_t _n = (uint64_t)(n); memcpy((ov) + 8, &_n, 8); } while (0)
#define RT_OV_EVENT(ov) rd64((uint64_t)(uintptr_t)(ov) + 24)
#endif

/* --- Overlapped reads that can't complete yet on pipes opened for overlapped I/O ---
   ReadFile returns ERROR_IO_PENDING and a worker thread finishes the read when data or the end
   of the pipe arrives: it fills the OVERLAPPED, signals its event and queues the completion
   packet. CancelIo(Ex) and closing the handle cancel it and wait for the worker, so it never
   touches a descriptor number that was reused. 64-bit guests only: an x86 guest's OVERLAPPED
   is converted for the call and doesn't outlive it.
   shortcut: one pending read per descriptor; a second one on the same pipe reads synchronously.
   Keep a queue per descriptor if an app issues several at once. */
static uint8_t g_fd_async[4096];          /* the handle was opened for overlapped I/O */
typedef struct { bool pending, cancel; pthread_t thread; int fd; uint8_t *buf; uint32_t len; uint8_t *ov; uint64_t tid; } RtAsyncRead;
static RtAsyncRead g_async_reads[4096];
static pthread_mutex_t g_async_mu = PTHREAD_MUTEX_INITIALIZER;

static void *rt_async_read_thread(void *p) {
    RtAsyncRead *r = (RtAsyncRead*)p;
    uint64_t status = 0, bytes = 0;
    for (;;) {
        pthread_mutex_lock(&g_async_mu);
        bool cancel = r->cancel;
        pthread_mutex_unlock(&g_async_mu);
        if (cancel) { status = 0xC0000120ULL; break; } /* STATUS_CANCELLED */
        struct pollfd pf = { r->fd, POLLIN, 0 };
        int pr = poll(&pf, 1, 20);
        if (pr < 0 && errno == EINTR) continue;
        if (pr == 0) continue;
        ssize_t n = read(r->fd, r->buf, r->len);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (n > 0) bytes = (uint64_t)n;
        else if (n == 0 || errno == ECONNRESET || errno == EPIPE) status = 0xC000014BULL; /* STATUS_PIPE_BROKEN */
        else status = 0xC0000185ULL; /* STATUS_IO_DEVICE_ERROR */
        break;
    }
    RT_OV_SET_INFO(r->ov, bytes);
    RT_OV_SET_STATUS(r->ov, status);
    uint64_t ev = RT_OV_EVENT(r->ov);
    if (!(ev & 1ULL)) rt_iocp_post_for_fd(r->fd, r->ov, status, bytes);
    ev &= ~1ULL;
    if (ev) rt_win_event_op(ev, 0); else rt_ko_broadcast();
    pthread_mutex_lock(&g_async_mu);
    r->pending = false;
    if (!r->cancel) pthread_detach(pthread_self()); /* else the canceller joins */
    pthread_mutex_unlock(&g_async_mu);
    return NULL;
}

/* Cancels the pending read on `fd` (only the one using `ov` when it is set, only one issued by
   thread `tid` when that is nonzero) and waits for its worker. */
static bool rt_async_read_cancel(int fd, const uint8_t *ov, uint64_t tid) {
    if (fd < 0 || fd >= 4096) return false;
    pthread_mutex_lock(&g_async_mu);
    RtAsyncRead *r = &g_async_reads[fd];
    if (!r->pending || r->cancel || (ov && r->ov != ov) || (tid && r->tid != tid)) { pthread_mutex_unlock(&g_async_mu); return false; }
    r->cancel = true;
    pthread_t t = r->thread;
    pthread_mutex_unlock(&g_async_mu);
    pthread_join(t, NULL);
    pthread_mutex_lock(&g_async_mu);
    r->cancel = false;
    pthread_mutex_unlock(&g_async_mu);
    return true;
}

static bool rt_async_read_start(int fd, void *buf, uint32_t len, void *ov) {
    if (fd < 0 || fd >= 4096 || !__atomic_load_n(&g_fd_async[fd], __ATOMIC_ACQUIRE)) return false;
    struct pollfd pf = { fd, POLLIN, 0 };
    if (poll(&pf, 1, 0) != 0) return false; /* data, the end of the pipe or an error: completes now */
    pthread_mutex_lock(&g_async_mu);
    RtAsyncRead *r = &g_async_reads[fd];
    if (r->pending) { pthread_mutex_unlock(&g_async_mu); return false; }
    r->pending = true; r->cancel = false; r->fd = fd; r->buf = (uint8_t*)buf; r->len = len; r->ov = (uint8_t*)ov; r->tid = rt_thread_id();
    RT_OV_SET_STATUS(r->ov, 0x103); /* STATUS_PENDING */
    uint64_t ev = RT_OV_EVENT(r->ov) & ~1ULL;
    if (ev) rt_win_event_op(ev, 1);
    if (pthread_create(&r->thread, NULL, rt_async_read_thread, r) != 0) {
        r->pending = false;
        pthread_mutex_unlock(&g_async_mu);
        return false;
    }
    pthread_mutex_unlock(&g_async_mu);
    return true;
}

/* CancelIo(Ex): a pending connect or a pending read. */
static bool rt_pipe_cancel_io(int fd, const uint8_t *ov, uint64_t tid) {
    bool a = rt_pipe_cancel_connect(fd, ov, tid);
    bool b = rt_async_read_cancel(fd, ov, tid);
    return a || b;
}

/* Closing a handle cancels its pending read first (typed closers run before the close). */
static bool rt_async_read_closer(uint64_t h) {
    int fd = rt_handle_to_fd(h);
    if (fd >= 0 && fd < 4096) {
        rt_async_read_cancel(fd, NULL, 0);
        __atomic_store_n(&g_fd_async[fd], 0, __ATOMIC_RELEASE);
    }
    return false;
}

/* Marks `fd` as opened for overlapped I/O and installs the hooks. */
static void rt_fd_set_async(int fd) {
#ifndef RT_ARCH_X86
    if (fd < 0 || fd >= 4096) return;
    rt_register_typed_closer(rt_async_read_closer);
    g_rt_async_read_hook = rt_async_read_start;
    g_rt_cancel_io_hook = rt_pipe_cancel_io;
    __atomic_store_n(&g_fd_async[fd], 1, __ATOMIC_RELEASE);
#else
    (void)fd;
#endif
}

typedef struct { int fd; uint8_t *ov; } RtPipeConnectJob;
static void *rt_pipe_connect_thread(void *p) {
    RtPipeConnectJob *j = (RtPipeConnectJob*)p;
    uint32_t err = rt_pipe_accept_into(j->fd, true);
    /* STATUS_CANCELLED, STATUS_PIPE_BROKEN */
    uint64_t status = err == 0 ? 0ULL : err == 995 ? 0xC0000120ULL : 0xC000014BULL, ev = 0;
    /* Publish the completion while the connect still counts as pending, so closing the pipe
       waits for it and can't drop the descriptor's port association first. */
    RT_OV_SET_INFO(j->ov, 0);
    RT_OV_SET_STATUS(j->ov, status);
    ev = RT_OV_EVENT(j->ov);
    /* An asynchronous completion queues a packet whatever its status, unless the event's low bit
       asks for none. */
    if (!(ev & 1ULL)) rt_iocp_post_for_fd(j->fd, j->ov, status, 0);
    ev &= ~1ULL;
    if (ev) rt_win_event_op(ev, 0); else rt_ko_broadcast();
    pthread_mutex_lock(&g_pipe_mu);
    g_pipe_inst[j->fd].conn_pending = false;
    if (!g_pipe_inst[j->fd].conn_cancel) pthread_detach(pthread_self()); /* else the canceller joins */
    pthread_mutex_unlock(&g_pipe_mu);
    free(j);
    return NULL;
}

static uint64_t rt_win_connect_named_pipe(uint64_t h, uint8_t *ov) {
    int fd = rt_handle_to_fd(h);
    pthread_mutex_lock(&g_pipe_mu);
    RtPipeServer *srv = (fd >= 0 && fd < 4096) ? g_pipe_inst[fd].srv : NULL;
    bool connected = srv && g_pipe_inst[fd].connected;
    bool overlapped = srv && srv->overlapped;
    bool pending = srv && g_pipe_inst[fd].conn_pending;
    pthread_mutex_unlock(&g_pipe_mu);
    if (!srv) { g_last_error = 6; return 0; }
    if (connected) { g_last_error = 535; return 0; } /* ERROR_PIPE_CONNECTED */
    if (pending) { g_last_error = 536; return 0; } /* ERROR_PIPE_LISTENING: a connect is already waiting */
    if (ov && overlapped) {
        RtPipeConnectJob *j = (RtPipeConnectJob*)malloc(sizeof(RtPipeConnectJob));
        if (!j) { g_last_error = 8; return 0; }
        j->fd = fd; j->ov = ov;
        RT_OV_SET_STATUS(ov, 0x103); /* STATUS_PENDING */
        uint64_t ev = RT_OV_EVENT(ov);
        if (ev) rt_win_event_op(ev, 1);
        /* The worker is created under the lock, so it cannot finish before it is recorded. */
        pthread_mutex_lock(&g_pipe_mu);
        RtPipeInst *in = &g_pipe_inst[fd];
        in->conn_pending = true; in->conn_cancel = false; in->conn_ov = ov; in->conn_tid = rt_thread_id();
        if (pthread_create(&in->conn_thread, NULL, rt_pipe_connect_thread, j) != 0) {
            in->conn_pending = false;
            pthread_mutex_unlock(&g_pipe_mu);
            free(j); g_last_error = 8; return 0;
        }
        pthread_mutex_unlock(&g_pipe_mu);
        g_last_error = 997; /* ERROR_IO_PENDING */
        return 0;
    }
    uint32_t err = rt_pipe_accept_into(fd, false);
    if (err) { g_last_error = err; return 0; }
    return 1;
}

static uint64_t rt_win_disconnect_named_pipe(uint64_t h) {
    int fd = rt_handle_to_fd(h);
    pthread_mutex_lock(&g_pipe_mu);
    RtPipeServer *srv = (fd >= 0 && fd < 4096) ? g_pipe_inst[fd].srv : NULL;
    if (!srv) { pthread_mutex_unlock(&g_pipe_mu); g_last_error = 6; return 0; }
    if (g_pipe_inst[fd].connected) {
        shutdown(fd, SHUT_RDWR);
        dup2(srv->listen_fd, fd); /* back to waiting for the next client */
        g_pipe_inst[fd].connected = false;
    }
    pthread_mutex_unlock(&g_pipe_mu);
    return 1;
}

/* Client side of CreateFile("\\.\pipe\name"). */
static uint64_t rt_named_pipe_open(const char *path, uint32_t access) {
    (void)access;
    char sock[108];
    if (!rt_pipe_socket_path(path, sock, sizeof(sock))) return RT_INVALID_HANDLE;
    int fd = rt_unix_connect(sock);
    if (fd < 0) { g_last_error = (errno == ENOENT) ? 2u : (errno == ECONNREFUSED) ? 231u : rt_errno_to_win32(errno); return RT_INVALID_HANDLE; }
    rt_fd_set_inherit(fd, false);
    rt_mark_win_pipe(fd, true);
    g_last_error = 0;
    return RT_HANDLE_FD_OFFSET + (uint64_t)fd;
}

static uint64_t rt_win_wait_named_pipe(const char *name, uint32_t ms) {
    char sock[108];
    if (!rt_pipe_socket_path(name, sock, sizeof(sock))) return 0;
    /* A listening socket means an instance can take a connection. Connecting to check would
       hand the server a client, so only the socket file is tested. */
    struct stat st;
    if (stat(sock, &st) != 0) { g_last_error = 2; return 0; }
    (void)ms;
    if (!S_ISSOCK(st.st_mode)) { g_last_error = 2; return 0; }
    return 1;
}

static uint64_t rt_win_set_pipe_state(uint64_t h, const uint32_t *mode) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    if (mode) {
        if (*mode & 2u) { g_last_error = 50; return 0; } /* PIPE_READMODE_MESSAGE */
        int fl = fcntl(fd, F_GETFL);
        if (fl >= 0) fcntl(fd, F_SETFL, (*mode & 1u) ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
    }
    return 1;
}

static uint64_t rt_win_get_pipe_state(uint64_t h, uint32_t *state, uint32_t *cur, uint16_t *user, uint32_t user_cap) {
    int fd = rt_handle_to_fd(h);
    if (fd < 0) { g_last_error = 6; return 0; }
    if (state) { int fl = fcntl(fd, F_GETFL); *state = (fl >= 0 && (fl & O_NONBLOCK)) ? 1u : 0u; }
    if (cur) {
        pthread_mutex_lock(&g_pipe_mu);
        *cur = (fd < 4096 && g_pipe_inst[fd].srv) ? g_pipe_inst[fd].srv->instances : 1u;
        pthread_mutex_unlock(&g_pipe_mu);
    }
    if (user && user_cap) {
        const char *u = getenv("USER");
        if (!u) u = "";
        if (rt_utf8_to_utf16_n(u, -1, NULL, 0) > user_cap) { g_last_error = 122; return 0; }
        rt_utf8_to_utf16_n(u, -1, user, user_cap);
    }
    return 1;
}

/* --- Proc/thread attribute lists: a header and up to `count` (attribute, value, size) --- */
static uint64_t rt_win_init_attr_list(uint8_t *list, uint32_t count, uint32_t flags, size_t *size) {
    if (flags || !size) { g_last_error = 87; return 0; }
    size_t need = 16 + 24 * (size_t)count;
    if (!list || *size < need) { *size = need; g_last_error = 122; return 0; }
    memset(list, 0, need);
    memcpy(list, &count, 4);
    return 1;
}

static uint64_t rt_win_update_attr_list(uint8_t *list, uint64_t attr, uint64_t value, uint64_t size) {
    if (!list) { g_last_error = 87; return 0; }
    uint32_t max = 0, used = 0;
    memcpy(&max, list, 4); memcpy(&used, list + 4, 4);
    if (used >= max) { g_last_error = 122; return 0; }
    uint8_t *e = list + 16 + 24 * (size_t)used;
    memcpy(e, &attr, 8); memcpy(e + 8, &value, 8); memcpy(e + 16, &size, 8);
    used++;
    memcpy(list + 4, &used, 4);
    return 1;
}

/* --- Toolhelp snapshots --- */
typedef struct { uint32_t pid, ppid, threads; char name[260]; } RtSnapProc;
typedef struct { uint32_t tid, owner; } RtSnapThread;
typedef struct {
    RtSnapProc *procs; size_t nprocs, proc_pos;
    RtSnapThread *threads; size_t nthreads, thread_pos;
    bool modules; uint32_t mod_pid; size_t mod_pos;
} RtSnapshot;

static void rt_snapshot_free(void *p) {
    RtSnapshot *s = (RtSnapshot*)p;
    if (!s) return;
    free(s->procs); free(s->threads); free(s);
}

static void rt_snap_add_proc(RtSnapshot *s, size_t *cap, uint32_t pid, uint32_t ppid, uint32_t threads, const char *name) {
    if (s->nprocs == *cap) {
        size_t nc = *cap ? *cap * 2 : 128;
        RtSnapProc *np = (RtSnapProc*)realloc(s->procs, nc * sizeof(RtSnapProc));
        if (!np) return;
        s->procs = np; *cap = nc;
    }
    RtSnapProc *e = &s->procs[s->nprocs++];
    e->pid = pid; e->ppid = ppid; e->threads = threads ? threads : 1;
    snprintf(e->name, sizeof(e->name), "%s", name);
}

static void rt_snap_processes(RtSnapshot *s) {
    size_t cap = 0;
    uint32_t self = (uint32_t)getpid();
    char self_name[260] = "";
    {
        char win[2048]; rt_win_exe_path(win, sizeof(win));
        const char *b = strrchr(win, '\\');
        snprintf(self_name, sizeof(self_name), "%s", b ? b + 1 : win);
    }
#ifdef __APPLE__
    int n = proc_listallpids(NULL, 0);
    if (n <= 0) return;
    pid_t *pids = (pid_t*)calloc((size_t)n + 64, sizeof(pid_t));
    if (!pids) return;
    n = proc_listallpids(pids, (int)(((size_t)n + 64) * sizeof(pid_t)));
    for (int i = 0; i < n; i++) {
        struct proc_bsdinfo bi;
        uint32_t ppid = 0, threads = 1;
        char name[260] = "";
        if (proc_pidinfo(pids[i], PROC_PIDTBSDINFO, 0, &bi, sizeof(bi)) == (int)sizeof(bi)) {
            ppid = bi.pbi_ppid;
            snprintf(name, sizeof(name), "%s", bi.pbi_name[0] ? bi.pbi_name : bi.pbi_comm);
        } else {
            proc_name(pids[i], name, sizeof(name));
        }
        struct proc_taskinfo ti;
        if (proc_pidinfo(pids[i], PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) == (int)sizeof(ti)) threads = (uint32_t)ti.pti_threadnum;
        rt_snap_add_proc(s, &cap, (uint32_t)pids[i], ppid, threads, (uint32_t)pids[i] == self ? self_name : name);
    }
    free(pids);
#else
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        char *end;
        long pid = strtol(de->d_name, &end, 10);
        if (*end || pid <= 0) continue;
        char path[64], buf[1024];
        snprintf(path, sizeof(path), "/proc/%ld/stat", pid);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        ssize_t got = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (got <= 0) continue;
        buf[got] = '\0';
        char *lp = strchr(buf, '('), *rp = strrchr(buf, ')');
        if (!lp || !rp || rp < lp) continue;
        char name[260];
        snprintf(name, sizeof(name), "%.*s", (int)(rp - lp - 1), lp + 1);
        /* After ")": state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime
           stime cutime cstime priority nice num_threads */
        long ppid = 0, threads = 1;
        char st;
        long f[17];
        if (sscanf(rp + 2, "%c %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld", &st, &ppid,
                   &f[0], &f[1], &f[2], &f[3], &f[4], &f[5], &f[6], &f[7], &f[8], &f[9], &f[10], &f[11], &f[12], &f[13], &f[14], &threads) >= 2) {}
        rt_snap_add_proc(s, &cap, (uint32_t)pid, (uint32_t)ppid, (uint32_t)threads, (uint32_t)pid == self ? self_name : name);
    }
    closedir(d);
#endif
}

static void rt_snap_threads(RtSnapshot *s) {
    /* Threads of this process only: other processes' threads are not visible without privileges. */
    size_t cap = 1 + 256;
    s->threads = (RtSnapThread*)calloc(cap, sizeof(RtSnapThread));
    if (!s->threads) return;
    s->threads[s->nthreads].tid = (uint32_t)rt_thread_id();
    s->threads[s->nthreads++].owner = (uint32_t)getpid();
#ifdef RT_HAVE_THREADS
    for (int i = 0; i < 1024 && s->nthreads < cap; i++) {
        uint32_t tid = 0;
        if (rt_thread_handle_state(RT_HANDLE_THREAD_OFFSET + (uint64_t)i, NULL, &tid) == 0 && tid != s->threads[0].tid) {
            s->threads[s->nthreads].tid = tid;
            s->threads[s->nthreads++].owner = (uint32_t)getpid();
        }
        if (rt_thread_handle_index(RT_HANDLE_THREAD_OFFSET + (uint64_t)i + 1) < 0) break;
    }
#endif
}

static uint64_t rt_win_toolhelp_snapshot(uint32_t flags, uint32_t pid) {
    if ((flags & 0x18u) && pid != 0 && pid != (uint32_t)getpid()) { g_last_error = 5; return RT_INVALID_HANDLE; }
    RtSnapshot *s = (RtSnapshot*)calloc(1, sizeof(RtSnapshot));
    if (!s) { g_last_error = 8; return RT_INVALID_HANDLE; }
    if (flags & 2u) rt_snap_processes(s);
    if (flags & 4u) rt_snap_threads(s);
    if (flags & 0x18u) { s->modules = true; s->mod_pid = (uint32_t)getpid(); }
    RtKObj *o = NULL;
    uint64_t h = rt_ko_create(RT_KO_OTHER, NULL, &o, NULL);
    if (!h) { rt_snapshot_free(s); return RT_INVALID_HANDLE; }
    pthread_mutex_lock(&g_ko_mu);
    o->ext = s; o->ext_free = rt_snapshot_free;
    pthread_mutex_unlock(&g_ko_mu);
    return h;
}

static RtSnapshot *rt_snapshot_get_locked(uint64_t h) {
    RtKObj *o = rt_ko_get_locked(h);
    return (o && o->type == RT_KO_OTHER && o->ext_free == rt_snapshot_free) ? (RtSnapshot*)o->ext : NULL;
}

/* PROCESSENTRY32(W): wide selects the UTF-16 name. */
static uint64_t rt_win_process32(uint64_t h, uint8_t *e, bool first, bool wide) {
    pthread_mutex_lock(&g_ko_mu);
    RtSnapshot *s = rt_snapshot_get_locked(h);
    if (!s || !e) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    uint32_t size = 0; memcpy(&size, e, 4);
    if (size < (wide ? 568u : 304u)) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 24; return 0; } /* ERROR_BAD_LENGTH */
    if (first) s->proc_pos = 0;
    if (s->proc_pos >= s->nprocs) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 18; return 0; }
    RtSnapProc p = s->procs[s->proc_pos++];
    pthread_mutex_unlock(&g_ko_mu);
    memset(e + 4, 0, (wide ? 568u : 304u) - 4);
    uint32_t one = 1, prio = 8;
    memcpy(e + 4, &one, 4);
    memcpy(e + 8, &p.pid, 4);
    memcpy(e + 28, &p.threads, 4);
    memcpy(e + 32, &p.ppid, 4);
    memcpy(e + 36, &prio, 4);
    if (wide) rt_utf8_to_utf16_n(p.name, -1, (uint16_t*)(void*)(e + 44), 260);
    else snprintf((char*)e + 44, 260, "%s", p.name);
    return 1;
}

static uint64_t rt_win_thread32(uint64_t h, uint8_t *e, bool first) {
    pthread_mutex_lock(&g_ko_mu);
    RtSnapshot *s = rt_snapshot_get_locked(h);
    if (!s || !e) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 6; return 0; }
    uint32_t size = 0; memcpy(&size, e, 4);
    if (size < 28u) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 24; return 0; }
    if (first) s->thread_pos = 0;
    if (s->thread_pos >= s->nthreads) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 18; return 0; }
    RtSnapThread t = s->threads[s->thread_pos++];
    pthread_mutex_unlock(&g_ko_mu);
    memset(e + 4, 0, 24);
    uint32_t prio = 8;
    memcpy(e + 8, &t.tid, 4);
    memcpy(e + 12, &t.owner, 4);
    memcpy(e + 16, &prio, 4);
    return 1;
}

/* MODULEENTRY32(W): the modules of this process (the program and its statically linked DLLs). */
static uint64_t rt_win_module32(uint64_t h, uint8_t *e, bool first, bool wide) {
    pthread_mutex_lock(&g_ko_mu);
    RtSnapshot *s = rt_snapshot_get_locked(h);
    if (!s || !e || !s->modules) { pthread_mutex_unlock(&g_ko_mu); g_last_error = s ? 18u : 6u; return 0; }
    uint32_t size = 0; memcpy(&size, e, 4);
    uint32_t need = wide ? 1080u : 568u;
    if (size < need) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 24; return 0; }
    if (first) s->mod_pos = 0;
    size_t count = 0;
    while (g_loaded_modules[count].name) count++;
    size_t idx = s->mod_pos;
    if ((count == 0 && idx > 0) || (count > 0 && idx >= count)) { pthread_mutex_unlock(&g_ko_mu); g_last_error = 18; return 0; }
    s->mod_pos++;
    pthread_mutex_unlock(&g_ko_mu);
    char exe[2048]; rt_win_exe_path(exe, sizeof(exe));
    const char *exe_base = strrchr(exe, '\\'); exe_base = exe_base ? exe_base + 1 : exe;
    uint64_t base = g_image_base;
    uint32_t msize = (uint32_t)g_pe_image_size;
    char modname[256], modpath[2048];
    if (count > 0 && idx > 0) {
        base = g_image_base + g_loaded_modules[idx].rva_offset;
        msize = g_loaded_modules[idx].image_size;
        snprintf(modname, sizeof(modname), "%s", g_loaded_modules[idx].name);
        snprintf(modpath, sizeof(modpath), "%.*s%s", (int)(exe_base - exe), exe, g_loaded_modules[idx].name);
    } else {
        if (count > 0) msize = g_loaded_modules[0].image_size;
        snprintf(modname, sizeof(modname), "%s", exe_base);
        snprintf(modpath, sizeof(modpath), "%s", exe);
    }
    memset(e + 4, 0, need - 4);
    uint32_t one = 1, pid = s->mod_pid;
    memcpy(e + 4, &one, 4);
    memcpy(e + 8, &pid, 4);
    memcpy(e + 12, &one, 4);
    memcpy(e + 16, &one, 4);
    memcpy(e + 24, &base, 8);
    memcpy(e + 32, &msize, 4);
    memcpy(e + 40, &base, 8);
    if (wide) {
        rt_utf8_to_utf16_n(modname, -1, (uint16_t*)(void*)(e + 48), 256);
        rt_utf8_to_utf16_n(modpath, -1, (uint16_t*)(void*)(e + 560), 260);
    } else {
        snprintf((char*)e + 48, 256, "%s", modname);
        snprintf((char*)e + 304, 260, "%s", modpath);
    }
    return 1;
}
"#;

/// Lowering bodies for the process family.
pub fn api_body(sym: &str) -> Option<&'static str> {
    Some(match sym {
        "rt_api_create_process_a" => {
            "c->rax = rt_win_create_process((const char*)(uintptr_t)c->rcx, (const char*)(uintptr_t)c->rdx, (uint32_t)rd64(c->rsp + 0x20) != 0, (uint32_t)rd64(c->rsp + 0x28), (const void*)(uintptr_t)rd64(c->rsp + 0x30), (const char*)(uintptr_t)rd64(c->rsp + 0x38), (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x40), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x48));"
        }
        "rt_api_create_process_w" => {
            "c->rax = rt_win_create_process_w((const uint16_t*)(uintptr_t)c->rcx, (const uint16_t*)(uintptr_t)c->rdx, (uint32_t)rd64(c->rsp + 0x20) != 0, (uint32_t)rd64(c->rsp + 0x28), (const void*)(uintptr_t)rd64(c->rsp + 0x30), (const uint16_t*)(uintptr_t)rd64(c->rsp + 0x38), (const uint8_t*)(uintptr_t)rd64(c->rsp + 0x40), (uint8_t*)(uintptr_t)rd64(c->rsp + 0x48));"
        }
        "rt_api_get_exit_code_process" => {
            "c->rax = rt_win_get_exit_code_process(c->rcx, (uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_open_process" => "c->rax = rt_win_open_process((uint32_t)c->rcx, (uint32_t)c->r8);",
        "rt_api_terminate_process" => {
            "c->rax = rt_win_terminate_process(c->rcx, (uint32_t)c->rdx);"
        }
        "rt_api_get_process_id" => "c->rax = rt_win_get_process_id(c->rcx);",
        "rt_api_get_process_times" => {
            "c->rax = rt_win_get_process_times(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint8_t*)(uintptr_t)c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_get_thread_times" => {
            "c->rax = rt_win_get_thread_times(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint8_t*)(uintptr_t)c->r9, (uint8_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_get_process_affinity_mask" => {
            "if (!rt_win_get_process_id(c->rcx)) c->rax = 0; else { uint64_t _m = rt_full_affinity(); if (c->rdx) wr64(c->rdx, _m); if (c->r8) wr64(c->r8, _m); c->rax = 1; }"
        }
        "rt_api_set_process_affinity_mask" => {
            "if (!rt_win_get_process_id(c->rcx)) c->rax = 0; else if (c->rdx == rt_full_affinity()) c->rax = 1; else { g_last_error = 50; c->rax = 0; }"
        }
        "rt_api_set_thread_affinity_mask" => {
            "uint64_t _m = rt_full_affinity(); if (!rt_handle_thread_id(c->rcx)) { g_last_error = 6; c->rax = 0; } else if ((c->rdx & _m) == _m) c->rax = _m; else { g_last_error = 50; c->rax = 0; }"
        }
        "rt_api_get_thread_group_affinity" => {
            "if (!c->rdx) { g_last_error = 998; c->rax = 0; } else { memset((void*)(uintptr_t)c->rdx, 0, 16); wr64(c->rdx, rt_full_affinity()); c->rax = 1; }"
        }
        "rt_api_get_priority_class" => "c->rax = rt_win_get_priority_class(c->rcx);",
        "rt_api_set_priority_class" => {
            "c->rax = rt_win_set_priority_class(c->rcx, (uint32_t)c->rdx);"
        }
        "rt_api_is_wow64_process" => {
            "if (!c->rdx) { g_last_error = 998; c->rax = 0; } else {\n#ifdef RT_ARCH_X86\n    wr32(c->rdx, 1);\n#else\n    wr32(c->rdx, 0);\n#endif\n    c->rax = 1; }"
        }
        "rt_api_query_full_process_image_name_w" => {
            "char _p[2048]; uint32_t *_sz = (uint32_t*)(uintptr_t)c->r9; if (!_sz || !c->r8) { g_last_error = 87; c->rax = 0; } else if (!rt_win_query_image_name(c->rcx, (uint32_t)c->rdx, _p, sizeof(_p))) c->rax = 0; else { size_t _need = rt_utf8_to_utf16_n(_p, -1, NULL, 0); if (_need > *_sz) { g_last_error = 122; c->rax = 0; } else { rt_utf8_to_utf16_n(_p, -1, (uint16_t*)(uintptr_t)c->r8, *_sz); *_sz = (uint32_t)(_need - 1); c->rax = 1; } }"
        }
        "rt_api_query_full_process_image_name_a" => {
            "char _p[2048]; uint32_t *_sz = (uint32_t*)(uintptr_t)c->r9; if (!_sz || !c->r8) { g_last_error = 87; c->rax = 0; } else if (!rt_win_query_image_name(c->rcx, (uint32_t)c->rdx, _p, sizeof(_p))) c->rax = 0; else { size_t _n = strlen(_p); if (_n + 1 > *_sz) { g_last_error = 122; c->rax = 0; } else { memcpy((void*)(uintptr_t)c->r8, _p, _n + 1); *_sz = (uint32_t)_n; c->rax = 1; } }"
        }
        "rt_api_read_process_memory" => {
            "size_t _d = 0; c->rax = rt_win_rw_process_memory(c->rcx, (uint8_t*)(uintptr_t)c->r8, (const uint8_t*)(uintptr_t)c->rdx, (size_t)c->r9, &_d); if (rd64(c->rsp + 0x20)) wr64(rd64(c->rsp + 0x20), _d);"
        }
        "rt_api_write_process_memory" => {
            "size_t _d = 0; c->rax = rt_win_rw_process_memory(c->rcx, (uint8_t*)(uintptr_t)c->rdx, (const uint8_t*)(uintptr_t)c->r8, (size_t)c->r9, &_d); if (rd64(c->rsp + 0x20)) wr64(rd64(c->rsp + 0x20), _d);"
        }
        "rt_api_flush_instruction_cache" => "c->rax = 1;",
        "rt_api_generate_console_ctrl_event" => {
            "c->rax = rt_win_generate_ctrl_event((uint32_t)c->rcx, (uint32_t)c->rdx);"
        }
        "rt_api_create_pipe" => {
            "c->rax = rt_win_create_pipe_ex((uint64_t*)(uintptr_t)c->rcx, (uint64_t*)(uintptr_t)c->rdx, (const uint8_t*)(uintptr_t)c->r8);"
        }
        "rt_api_nt_open_file" => {
            "c->rax = rt_nt_open_file((uint64_t*)(uintptr_t)c->rcx, (const uint8_t*)(uintptr_t)c->r8, (uint8_t*)(uintptr_t)c->r9);"
        }
        "rt_api_nt_create_named_pipe_file" => {
            "c->rax = rt_nt_create_named_pipe_file((uint64_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (const uint8_t*)(uintptr_t)c->r8, (uint8_t*)(uintptr_t)c->r9, (uint32_t)rd64(c->rsp + 0x30));"
        }
        "rt_api_peek_named_pipe" => {
            "c->rax = rt_win_peek_pipe(c->rcx, (void*)(uintptr_t)c->rdx, (uint32_t)c->r8, (uint32_t*)(uintptr_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20), (uint32_t*)(uintptr_t)rd64(c->rsp + 0x28));"
        }
        "rt_api_create_named_pipe_a" => {
            "c->rax = c->rcx ? rt_win_create_named_pipe((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9) : (g_last_error = 87, RT_INVALID_HANDLE);"
        }
        "rt_api_create_named_pipe_w" => {
            "char _n[1024]; c->rax = (c->rcx && rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _n, sizeof(_n))) ? rt_win_create_named_pipe(_n, (uint32_t)c->rdx, (uint32_t)c->r8, (uint32_t)c->r9) : (g_last_error = 87, RT_INVALID_HANDLE);"
        }
        "rt_api_connect_named_pipe" => {
            "c->rax = rt_win_connect_named_pipe(c->rcx, (uint8_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_disconnect_named_pipe" => "c->rax = rt_win_disconnect_named_pipe(c->rcx);",
        "rt_api_wait_named_pipe_a" => {
            "c->rax = c->rcx ? rt_win_wait_named_pipe((const char*)(uintptr_t)c->rcx, (uint32_t)c->rdx) : (g_last_error = 87, 0);"
        }
        "rt_api_wait_named_pipe_w" => {
            "char _n[1024]; c->rax = (c->rcx && rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rcx, _n, sizeof(_n))) ? rt_win_wait_named_pipe(_n, (uint32_t)c->rdx) : (g_last_error = 87, 0);"
        }
        "rt_api_set_named_pipe_handle_state" => {
            "c->rax = rt_win_set_pipe_state(c->rcx, (const uint32_t*)(uintptr_t)c->rdx);"
        }
        "rt_api_get_named_pipe_handle_state_w" => {
            "if (c->r9) wr32(c->r9, 0); if (rd64(c->rsp + 0x20)) wr32(rd64(c->rsp + 0x20), 0); c->rax = rt_win_get_pipe_state(c->rcx, (uint32_t*)(uintptr_t)c->rdx, (uint32_t*)(uintptr_t)c->r8, (uint16_t*)(uintptr_t)rd64(c->rsp + 0x28), (uint32_t)rd64(c->rsp + 0x30));"
        }
        "rt_api_init_proc_thread_attr_list" => {
            "c->rax = rt_win_init_attr_list((uint8_t*)(uintptr_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8, (size_t*)(uintptr_t)c->r9);"
        }
        "rt_api_update_proc_thread_attr" => {
            "c->rax = rt_win_update_attr_list((uint8_t*)(uintptr_t)c->rcx, c->r8, c->r9, rd64(c->rsp + 0x20));"
        }
        "rt_api_create_job_object_a" => {
            "c->rax = rt_win_create_job_object((const char*)(uintptr_t)c->rdx);"
        }
        "rt_api_create_job_object_w" => {
            "char _n[1024]; if (c->rdx && !rt_utf16_to_utf8((const uint16_t*)(uintptr_t)c->rdx, _n, sizeof(_n))) { g_last_error = 206; c->rax = 0; } else c->rax = rt_win_create_job_object(c->rdx ? _n : NULL);"
        }
        "rt_api_assign_process_to_job_object" => {
            "c->rax = rt_win_assign_process_to_job(c->rcx, c->rdx);"
        }
        "rt_api_terminate_job_object" => "c->rax = rt_win_terminate_job(c->rcx, (uint32_t)c->rdx);",
        "rt_api_query_information_job_object" => {
            "c->rax = rt_win_query_job(c->rcx, (uint32_t)c->rdx, (uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9, (uint32_t*)(uintptr_t)rd64(c->rsp + 0x20));"
        }
        "rt_api_set_information_job_object" => {
            "c->rax = rt_win_set_job(c->rcx, (uint32_t)c->rdx, (const uint8_t*)(uintptr_t)c->r8, (uint32_t)c->r9);"
        }
        "rt_api_is_process_in_job" => {
            "c->rax = rt_win_is_process_in_job(c->rcx, c->rdx, (uint32_t*)(uintptr_t)c->r8);"
        }
        "rt_api_nt_suspend_process" => "c->rax = rt_nt_suspend_resume_process(c->rcx, true);",
        "rt_api_nt_resume_process" => "c->rax = rt_nt_suspend_resume_process(c->rcx, false);",
        "rt_api_create_toolhelp_snapshot" => {
            "c->rax = rt_win_toolhelp_snapshot((uint32_t)c->rcx, (uint32_t)c->rdx);"
        }
        "rt_api_process32_first" => {
            "c->rax = rt_win_process32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, true, false);"
        }
        "rt_api_process32_next" => {
            "c->rax = rt_win_process32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, false, false);"
        }
        "rt_api_process32_first_w" => {
            "c->rax = rt_win_process32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, true, true);"
        }
        "rt_api_process32_next_w" => {
            "c->rax = rt_win_process32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, false, true);"
        }
        "rt_api_thread32_first" => {
            "c->rax = rt_win_thread32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, true);"
        }
        "rt_api_thread32_next" => {
            "c->rax = rt_win_thread32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, false);"
        }
        "rt_api_module32_first" => {
            "c->rax = rt_win_module32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, true, false);"
        }
        "rt_api_module32_next" => {
            "c->rax = rt_win_module32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, false, false);"
        }
        "rt_api_module32_first_w" => {
            "c->rax = rt_win_module32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, true, true);"
        }
        "rt_api_module32_next_w" => {
            "c->rax = rt_win_module32(c->rcx, (uint8_t*)(uintptr_t)c->rdx, false, true);"
        }
        "rt_api_pss_capture_snapshot" => "c->rax = 50;", /* ERROR_NOT_SUPPORTED */
        "rt_api_pss_free_snapshot" | "rt_api_pss_query_snapshot" => "c->rax = 6;", /* ERROR_INVALID_HANDLE */
        _ => return None,
    })
}
