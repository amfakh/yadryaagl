/* yadryaagl: yet another Discord RPC for yet another anime game launcher (macOS, Wine).
 *
 * Watches for GAME_EXE. While it runs in a Wine prefix this daemon
 *  - publishes a basic "Playing <game>" activity to Discord itself, and
 *  - runs discord-bridge.exe in that prefix so the game's own Rich Presence reaches Discord.
 *    The helper creates \\.\pipe\discord-ipc-N and connects back to the relay below, which
 *    forwards frames to Discord's Unix socket.
 * The helper is stopped when the game exits: a live helper would keep the prefix's wineserver
 * (and the launcher waiting on it) running. The game's own presence replaces the basic one. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <uuid/uuid.h>

#define GAME_EXE "PetitPlanet.exe"
/* "Petit Planet" in Discord's public detectable-games catalog. */
#define GAME_APP_ID "1555078804370890823"
#define MAX_FRAME (1u << 20)
#define MAX_HELPERS 8
#define SCAN_SECONDS 2

static char token[37];
static unsigned short port;
static char helper_exe[PATH_MAX];
static volatile sig_atomic_t quitting;
static int game_pipes; /* pipes the game itself has open, i.e. it publishes its own presence */

/* Prints a timestamped line to stderr (the LaunchAgent log). */
static void log_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_line(const char *fmt, ...) {
    char stamp[32];
    time_t now = time(NULL);
    strftime(stamp, sizeof(stamp), "%F %T", localtime(&now));
    fprintf(stderr, "%s ", stamp);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

/* ---------- socket helpers ---------- */

/* Reads exactly n bytes; returns 0 on EOF, error or receive timeout. */
static int read_full(int fd, void *buf, size_t n) {
    char *p = buf;
    while (n > 0) {
        ssize_t r = recv(fd, p, n, 0);
        if (r <= 0) return 0;
        p += r;
        n -= (size_t)r;
    }
    return 1;
}

/* Writes exactly n bytes; returns 0 on error. */
static int write_full(int fd, const void *buf, size_t n) {
    const char *p = buf;
    while (n > 0) {
        ssize_t w = send(fd, p, n, 0);
        if (w <= 0) return 0;
        p += w;
        n -= (size_t)w;
    }
    return 1;
}

/* Sets how long a blocking read on fd may wait; 0 means forever. */
static void set_read_timeout(int fd, int seconds) {
    struct timeval tv = {seconds, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}

/* Connects to Discord's Unix socket, preferring slot `index`; returns -1 if Discord is not running. */
static int connect_discord(unsigned index) {
    const char *dirs[] = {getenv("XDG_RUNTIME_DIR"), getenv("TMPDIR"), "/tmp"};
    for (unsigned slot = 0; slot < 10; slot++) {
        for (int d = 0; d < 3; d++) {
            if (!dirs[d] || !*dirs[d]) continue;
            struct sockaddr_un addr = {.sun_family = AF_UNIX};
            int len = snprintf(addr.sun_path, sizeof(addr.sun_path), "%s%sdiscord-ipc-%u", dirs[d],
                               dirs[d][strlen(dirs[d]) - 1] == '/' ? "" : "/", (slot + index) % 10);
            if (len <= 0 || (size_t)len >= sizeof(addr.sun_path)) continue;
            int s = socket(AF_UNIX, SOCK_STREAM, 0);
            if (s < 0) continue;
            if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) == 0) return s;
            close(s);
        }
    }
    return -1;
}

/* ---------- relay: Wine helper <-> Discord ---------- */

/* Replaces the number after "pid": in a SET_ACTIVITY payload with our PID (a Wine PID means
 * nothing to Discord on macOS). Returns a new buffer, or NULL when nothing needs changing. */
static char *rewrite_pid(const char *json, uint32_t len, uint32_t *out_len) {
    if (!memmem(json, len, "SET_ACTIVITY", 12)) return NULL;
    const char *key = memmem(json, len, "\"pid\"", 5);
    if (!key) return NULL;
    const char *p = key + 5, *end = json + len;
    while (p < end && (*p == ' ' || *p == ':')) p++;
    const char *digits = p;
    while (p < end && *p >= '0' && *p <= '9') p++;
    if (p == digits) return NULL;
    char num[16];
    int n = snprintf(num, sizeof(num), "%d", (int)getpid());
    uint32_t head = (uint32_t)(digits - json), tail = (uint32_t)(end - p);
    char *out = malloc(head + (uint32_t)n + tail);
    if (!out) return NULL;
    memcpy(out, json, head);
    memcpy(out + head, num, (size_t)n);
    memcpy(out + head + n, p, tail);
    *out_len = head + (uint32_t)n + tail;
    return out;
}

/* Thread: copies Discord's replies back to the game until either side closes. */
static void *discord_to_game(void *arg) {
    int *fds = arg; /* [0] game side, [1] Discord */
    char buf[16384];
    ssize_t n;
    while ((n = recv(fds[1], buf, sizeof(buf), 0)) > 0)
        if (!write_full(fds[0], buf, (size_t)n)) break;
    shutdown(fds[0], SHUT_RDWR);
    shutdown(fds[1], SHUT_RDWR);
    return NULL;
}

/* Relays one game pipe connection to Discord, rewriting the PID of each SET_ACTIVITY frame. */
static void serve_pipe(int game, unsigned index) {
    int discord = connect_discord(index);
    log_line("game opened discord-ipc-%u, Discord %s", index, discord < 0 ? "not reachable" : "connected");
    if (discord < 0) return; /* the game sees a closed pipe and retries */
    int fds[2] = {game, discord};
    pthread_t back;
    if (pthread_create(&back, NULL, discord_to_game, fds) != 0) {
        close(discord);
        return;
    }
    __atomic_add_fetch(&game_pipes, 1, __ATOMIC_SEQ_CST);
    for (;;) {
        uint32_t header[2]; /* opcode and length, little-endian like this host */
        if (!read_full(game, header, 8) || header[1] > MAX_FRAME) break;
        char *payload = malloc(header[1] ? header[1] : 1);
        if (!payload || !read_full(game, payload, header[1])) {
            free(payload);
            break;
        }
        char *patched = header[0] == 1 ? rewrite_pid(payload, header[1], &header[1]) : NULL;
        int ok = write_full(discord, header, 8) && write_full(discord, patched ? patched : payload, header[1]);
        free(patched);
        free(payload);
        if (!ok) break;
    }
    shutdown(discord, SHUT_RDWR);
    shutdown(game, SHUT_RDWR);
    pthread_join(back, NULL);
    close(discord);
    __atomic_sub_fetch(&game_pipes, 1, __ATOMIC_SEQ_CST);
}

/* Thread: authenticates one helper connection (token + slot byte) and serves it. Slot 255 is the
 * helper's control connection, which only has to stay open; its closing ends the helper. */
static void *client(void *arg) {
    int fd = (int)(intptr_t)arg;
    char auth[37];
    set_read_timeout(fd, 3);
    if (read_full(fd, auth, 37) && memcmp(auth, token, 36) == 0) {
        unsigned char slot = (unsigned char)auth[36];
        set_read_timeout(fd, 0);
        if (slot == 255) {
            char drain[64];
            while (recv(fd, drain, sizeof(drain), 0) > 0) {}
        } else if (slot < 10) {
            serve_pipe(fd, slot);
        }
    }
    close(fd);
    return NULL;
}

/* Thread: accepts helper connections on the loopback listener. */
static void *accept_loop(void *arg) {
    int srv = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(srv, NULL, NULL);
        if (fd < 0) continue;
        pthread_t t;
        if (pthread_create(&t, NULL, client, (void *)(intptr_t)fd) == 0) pthread_detach(t);
        else close(fd);
    }
    return NULL;
}

/* Starts the loopback listener on a free port; returns 0 on failure. */
static int start_relay(void) {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t size = sizeof(addr);
    pthread_t t;
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 32) != 0 ||
        getsockname(srv, (struct sockaddr *)&addr, &size) != 0 ||
        pthread_create(&t, NULL, accept_loop, (void *)(intptr_t)srv) != 0) return 0;
    port = ntohs(addr.sin_port);
    pthread_detach(t);
    return 1;
}

/* ---------- finding the game ---------- */

struct game { char prefix[PATH_MAX]; char wine[PATH_MAX]; char **env; };
struct helper { char prefix[PATH_MAX]; pid_t pid; int seen; };
static struct helper helpers[MAX_HELPERS];

/* Reads argv[0] and the environment of a process of ours through KERN_PROCARGS2. */
static int read_procargs(pid_t pid, char *argv0, size_t argv0_size, char ***env_out) {
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, pid};
    size_t size = 0;
    if (sysctl(mib, 3, NULL, &size, NULL, 0) != 0 || size < 8) return 0;
    char *buf = malloc(size);
    if (!buf || sysctl(mib, 3, buf, &size, NULL, 0) != 0) {
        free(buf);
        return 0;
    }
    int argc;
    memcpy(&argc, buf, sizeof(argc));
    char *p = buf + sizeof(argc), *end = buf + size;
    p += strnlen(p, (size_t)(end - p)); /* exec path */
    while (p < end && *p == '\0') p++;
    snprintf(argv0, argv0_size, "%.*s", (int)strnlen(p, (size_t)(end - p)), p);
    for (int i = 0; i < argc && p < end; i++) p += strnlen(p, (size_t)(end - p)) + 1;
    int count = 0;
    for (char *q = p; q < end && *q; q += strlen(q) + 1) count++;
    char **env = calloc((size_t)count + 4, sizeof(char *)); /* room for the helper's three variables */
    int n = 0;
    for (char *q = p; q < end && *q && n < count; q += strlen(q) + 1) env[n++] = strdup(q);
    *env_out = env;
    free(buf);
    return 1;
}

/* Frees an environment from read_procargs. */
static void free_env(char **env) {
    for (char **e = env; e && *e; e++) free(*e);
    free(env);
}

/* Returns the value of NAME in env, or NULL. */
static const char *env_get(char **env, const char *name) {
    size_t n = strlen(name);
    for (char **e = env; *e; e++)
        if (strncmp(*e, name, n) == 0 && (*e)[n] == '=') return *e + n + 1;
    return NULL;
}

/* Lists the kernel addresses tying a process's Unix sockets together: `peer` picks the address
 * of the other end (held by a client), otherwise the socket's own (held by a server). */
static int socket_ids(pid_t pid, int peer, uint64_t *out, int max) {
    int bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, NULL, 0);
    if (bytes <= 0) return 0;
    struct proc_fdinfo *fds = malloc((size_t)bytes);
    if (!fds) return 0;
    bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds, bytes);
    int n = 0;
    for (int i = 0; i < bytes / (int)sizeof(*fds) && n < max; i++) {
        struct socket_fdinfo si;
        if (fds[i].proc_fdtype != PROX_FDTYPE_SOCKET ||
            proc_pidfdinfo(pid, fds[i].proc_fd, PROC_PIDFDSOCKETINFO, &si, sizeof(si)) <= 0 ||
            si.psi.soi_family != AF_UNIX) continue;
        uint64_t id = peer ? si.psi.soi_proto.pri_un.unsi_conn_pcb : si.psi.soi_pcb;
        if (id) out[n++] = id;
    }
    free(fds);
    return n;
}

/* True when a Wine process is connected to the wineserver (they share a Unix socket pair). */
static int serves_process(pid_t server, pid_t process) {
    static uint64_t client_ends[4096], server_ends[4096];
    int nc = socket_ids(process, 1, client_ends, 4096), ns = socket_ids(server, 0, server_ends, 4096);
    for (int i = 0; i < nc; i++)
        for (int j = 0; j < ns; j++)
            if (client_ends[i] == server_ends[j]) return 1;
    return 0;
}

/* Finds every wineserver that serves a running GAME_EXE. Wine clears the environment of its
 * child processes, so the prefix, loader and sync settings come from the wineserver instead. */
static int find_games(struct game *out, int max) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_UID, (int)getuid()};
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0) return 0;
    size += 16 * sizeof(struct kinfo_proc); /* processes may start between the two calls */
    struct kinfo_proc *procs = malloc(size);
    if (!procs) return 0;
    pid_t games[64], servers[MAX_HELPERS * 4];
    int ng = 0, ns = 0, found = 0;
    if (sysctl(mib, 4, procs, &size, NULL, 0) == 0) {
        for (size_t i = 0; i < size / sizeof(*procs); i++) {
            pid_t pid = procs[i].kp_proc.p_pid;
            if (strcmp(procs[i].kp_proc.p_comm, "wineserver") == 0) {
                if (ns < (int)(sizeof(servers) / sizeof(*servers))) servers[ns++] = pid;
                continue;
            }
            char argv0[PATH_MAX], **env = NULL;
            if (ng >= 64 || !read_procargs(pid, argv0, sizeof(argv0), &env)) continue;
            free_env(env);
            size_t a = strlen(argv0), g = strlen(GAME_EXE);
            while (a > 0 && argv0[a - 1] == ' ') argv0[--a] = '\0'; /* Wine pads the command line */
            if (a >= g && strcasecmp(argv0 + a - g, GAME_EXE) == 0) games[ng++] = pid;
        }
    }
    free(procs);
    for (int s = 0; ng > 0 && s < ns && found < max; s++) {
        int serves = 0;
        for (int g = 0; g < ng && !serves; g++) serves = serves_process(servers[s], games[g]);
        char dir[PATH_MAX], argv0[PATH_MAX], **env = NULL;
        if (!serves || proc_pidpath(servers[s], dir, sizeof(dir)) <= 0 ||
            !read_procargs(servers[s], argv0, sizeof(argv0), &env)) continue;
        const char *prefix = env_get(env, "WINEPREFIX");
        char *slash = strrchr(dir, '/');
        if (!prefix || !slash) {
            free_env(env);
            continue;
        }
        *slash = '\0';
        /* The loader (wine64, or wine in WoW64 builds) sits next to wineserver. */
        snprintf(out[found].wine, sizeof(out[found].wine), "%s/wine64", dir);
        if (access(out[found].wine, X_OK) != 0) snprintf(out[found].wine, sizeof(out[found].wine), "%s/wine", dir);
        snprintf(out[found].prefix, sizeof(out[found].prefix), "%s", prefix);
        out[found++].env = env;
    }
    return found;
}

/* ---------- helper process in the Wine prefix ---------- */

/* Starts discord-bridge.exe in the game's prefix with the wineserver's own environment, so the
 * sync mode matches. The helper reads its token, port and prefix from HIGHBALL_DISCORD_*. */
static void start_helper(struct helper *h, struct game *g) {
    char win_path[PATH_MAX + 2] = "Z:";
    for (char *s = helper_exe, *d = win_path + 2; *s; s++, d++) *d = *s == '/' ? '\\' : *s;
    char *extra[3];
    asprintf(&extra[0], "HIGHBALL_DISCORD_TOKEN=%s", token);
    asprintf(&extra[1], "HIGHBALL_DISCORD_PORT=%u", port);
    asprintf(&extra[2], "HIGHBALL_DISCORD_PREFIX=%s", g->prefix);
    size_t n = 0;
    while (g->env[n]) n++;
    memcpy(&g->env[n], extra, sizeof(extra));
    posix_spawn_file_actions_t quiet;
    posix_spawn_file_actions_init(&quiet);
    posix_spawn_file_actions_addopen(&quiet, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&quiet, 2, "/dev/null", O_WRONLY, 0);
    char *argv[] = {g->wine, win_path, NULL};
    int rc = posix_spawn(&h->pid, g->wine, &quiet, NULL, argv, g->env);
    posix_spawn_file_actions_destroy(&quiet);
    snprintf(h->prefix, sizeof(h->prefix), "%s", g->prefix);
    if (rc != 0) {
        h->pid = 0;
        log_line("could not start helper in %s: %s", g->prefix, strerror(rc));
    } else {
        log_line("started helper pid %d in %s", h->pid, g->prefix);
    }
}

/* Stops a helper (SIGTERM, then SIGKILL after 3 s) so the prefix's wineserver can exit. */
static void stop_helper(struct helper *h) {
    if (h->pid <= 0) return;
    kill(h->pid, SIGTERM);
    for (int i = 0; i < 30; i++) {
        if (waitpid(h->pid, NULL, WNOHANG) == h->pid) {
            h->pid = 0;
            return;
        }
        usleep(100000);
    }
    kill(h->pid, SIGKILL);
    waitpid(h->pid, NULL, 0);
    h->pid = 0;
}

/* Starts a helper for each newly seen game prefix and stops the ones whose game is gone. */
static void sync_helpers(struct game *games, int count) {
    for (int i = 0; i < MAX_HELPERS; i++) {
        helpers[i].seen = 0;
        if (helpers[i].prefix[0] && helpers[i].pid > 0 && waitpid(helpers[i].pid, NULL, WNOHANG) == helpers[i].pid)
            helpers[i].pid = 0; /* exited by itself; stays listed until its game is gone */
    }
    for (int g = 0; g < count; g++) {
        struct helper *slot = NULL, *empty = NULL;
        for (int i = 0; i < MAX_HELPERS; i++) {
            if (helpers[i].prefix[0] && strcmp(helpers[i].prefix, games[g].prefix) == 0) slot = &helpers[i];
            if (!helpers[i].prefix[0] && !empty) empty = &helpers[i];
        }
        if (!slot && empty) {
            slot = empty;
            start_helper(slot, &games[g]);
        }
        if (slot) slot->seen = 1;
        free_env(games[g].env);
    }
    for (int i = 0; i < MAX_HELPERS; i++) {
        if (helpers[i].prefix[0] && !helpers[i].seen) {
            log_line("game gone from %s, stopping helper", helpers[i].prefix);
            stop_helper(&helpers[i]);
            helpers[i].prefix[0] = '\0';
        }
    }
}

/* ---------- basic presence: "Playing <game>" without the game's help ---------- */

static int presence_fd = -1;

/* Sends one Discord IPC frame (opcode + length + JSON). */
static int send_frame(int fd, uint32_t opcode, const char *json) {
    uint32_t header[2] = {opcode, (uint32_t)strlen(json)};
    return write_full(fd, header, 8) && write_full(fd, json, header[1]);
}

/* Closes the basic presence connection, which makes Discord clear the activity. */
static void presence_stop(void) {
    if (presence_fd < 0) return;
    close(presence_fd);
    presence_fd = -1;
    log_line("basic presence cleared");
}

/* Keeps a minimal activity published while the game runs, unless the game publishes its own. */
static void presence_update(int game_running) {
    if (presence_fd >= 0) {
        char drain[4096]; /* discard Discord's replies; a closed socket means Discord restarted */
        ssize_t n = recv(presence_fd, drain, sizeof(drain), MSG_DONTWAIT);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) presence_stop();
    }
    if (!game_running || __atomic_load_n(&game_pipes, __ATOMIC_SEQ_CST) > 0) {
        presence_stop();
        return;
    }
    if (presence_fd >= 0) return;
    int fd = connect_discord(0);
    if (fd < 0) return; /* Discord is not running; retried on the next scan */
    set_read_timeout(fd, 2);
    uint32_t ready[2];
    char activity[256];
    snprintf(activity, sizeof(activity),
             "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"1\",\"args\":{\"pid\":%d,\"activity\":{\"timestamps\":{\"start\":%ld}}}}",
             (int)getpid(), (long)time(NULL));
    if (!send_frame(fd, 0, "{\"v\":1,\"client_id\":\"" GAME_APP_ID "\"}") || !read_full(fd, ready, 8) ||
        !send_frame(fd, 1, activity)) {
        close(fd);
        return;
    }
    presence_fd = fd;
    log_line("basic presence published");
}

/* ---------- main loop ---------- */

/* Signal handler: asks the main loop to stop. */
static void on_signal(int sig) {
    (void)sig;
    quitting = 1;
}

/* Sets up the relay and polls for the game until stopped. */
int main(void) {
    uint32_t len = sizeof(helper_exe);
    char exe[PATH_MAX];
    if (_NSGetExecutablePath(exe, &len) != 0 || !realpath(exe, helper_exe)) return 1;
    char *name = strrchr(helper_exe, '/') + 1; /* the helper sits next to this binary */
    snprintf(name, sizeof(helper_exe) - (size_t)(name - helper_exe), "discord-bridge.exe");
    if (access(helper_exe, R_OK) != 0) {
        log_line("missing %s", helper_exe);
        return 1;
    }
    uuid_t id;
    uuid_generate_random(id);
    uuid_unparse_lower(id, token);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    if (!start_relay()) {
        log_line("could not start relay");
        return 1;
    }
    log_line("watching for %s, relay on 127.0.0.1:%u", GAME_EXE, port);
    while (!quitting) {
        struct game games[MAX_HELPERS];
        int count = find_games(games, MAX_HELPERS);
        presence_update(count > 0);
        sync_helpers(games, count);
        sleep(SCAN_SECONDS);
    }
    for (int i = 0; i < MAX_HELPERS; i++) stop_helper(&helpers[i]);
    return 0;
}
