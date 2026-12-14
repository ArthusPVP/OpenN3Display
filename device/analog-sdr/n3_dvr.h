/* MIT. Quick menu, playback and non-blocking recorder control. */
#include "n3_avc.h"
#include "n3_play.h"
#include <dirent.h>
#define DVR_COMMAND DVR_DIR "dvr.request"
#define AVC_LEASE DVR_DIR "analog-on"
#define AVC_ACK DVR_DIR "analog-ack"
static pid_t worker;
static int fallback, playing, avi_active;
static uint64_t started, guard_check, next_frame;
static replay player;
static struct {
    char path[160];
    time_t stamp;
} clips[128];
static unsigned selected, clip_count;
static int clip_order(const void *left, const void *right) {
    const __typeof__(*clips) *a = left, *b = right;
    if (a->stamp == b->stamp)
        return strcmp(b->path, a->path);
    return a->stamp > b->stamp ? -1 : 1;
}
static void browse(void) {
    const char *roots[] = {SD_FOLDER, SD_ROOT "/DCIM/OpenN3Display", BENCH_FOLDER,
                           "/sdcard/DCIM/OpenN3Display", "/mnt/media_rw/emulated/DCIM/OpenN3Display"};
    clip_count = selected = 0;
    for (unsigned i = 0; i < sizeof roots / sizeof *roots; i++) {
        DIR *d = opendir(roots[i]);
        if (!d)
            continue;
        struct dirent *e;
        while ((e = readdir(d))) {
            const char *n = e->d_name;
            int dji = strlen(n) == 12 && !strncasecmp(n, "DJI_", 4) &&
                      strspn(n + 4, "0123456789") == 4 && !strcasecmp(n + 8, ".MP4");
            if (!dji && (strlen(n) != 11 || strncmp(n, "N3_", 3) || strspn(n + 3, "0123456789") != 4 ||
                         (strcasecmp(n + 7, ".mp4") && strcasecmp(n + 7, ".avi"))))
                continue;
            struct stat st;
            if (fstatat(dirfd(d), n, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
                continue;
            if (dji) {
                char mark[13];
                int fd = openat(dirfd(d), n, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
                if (fd < 0)
                    continue;
                ssize_t got = pread(fd, mark, sizeof mark, 44);
                close(fd);
                if (got != 13 || memcmp(mark, "OpenN3Display", 13))
                    continue;
            }
            unsigned k = clip_count;
            if (k == 128) {
                k = 0;
                for (unsigned j = 1; j < 128; j++)
                    if (clips[j].stamp < clips[k].stamp)
                        k = j;
                if (st.st_mtime <= clips[k].stamp)
                    continue;
            } else
                clip_count++;
            snprintf(clips[k].path, sizeof clips[k].path, "%s/%s", roots[i], n);
            clips[k].stamp = st.st_mtime;
        }
        closedir(d);
    }
    qsort(clips, clip_count, sizeof clips[0], clip_order);
}
static void end_replay(void) {
    fprintf(stderr, "Replay ended at frame %u\n", player.index);
    replay_close(&player);
    playing = 0;
}
static void start_replay(input_ctl_t *ic) {
    if (!clip_count || worker || avi_active)
        return;
    int fd = open(clips[selected].path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return;
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return;
    }
    if (!replay_open(&player, f)) {
        end_replay();
        return;
    }
    fprintf(stderr, "Replay %s frames=%u\n", clips[selected].path, player.frames);
    playing = 1;
    next_frame = now_us();
    ic->menu_open = 0;
}
static void record_control(input_ctl_t *ic, int want, int mode) {
    if (!want) {
        unlink(AVC_REQUEST);
        fallback = 0;
        send_analog_cmd(ic->cmd_path, "record-stop\n");
        return;
    }
    if (worker || avi_active || playing)
        return;
    clip_count = 0;
    strcpy(replay_label, "DVR CLIPS   [OK TO BROWSE]");
    unlink(AVC_STATUS);
    if (mode != 1 && (mode >= 3 || access(SD_ROOT, F_OK) == 0)) {
        int fd = open(AVC_REQUEST, O_CREAT | O_WRONLY | O_NOFOLLOW | O_TRUNC, 0600);
        if (fd >= 0) {
            close(fd);
            char *args[] = {"n3_avc",
                            "--avc",
                            ic->aspect_16_9 ? "1" : "0",
                            mode == 2 || mode == 4 ? "1" : "0",
                            mode >= 3 ? "1" : "0",
                            NULL};
            extern char **environ;
            if (!posix_spawn(&worker, "/proc/self/exe", NULL, NULL, args, environ)) {
                started = now_us();
                fallback = 1;
                return;
            }
            worker = 0;
            unlink(AVC_REQUEST);
        }
    }
    send_analog_cmd(ic->cmd_path, "record-start\n");
}
static void dvr_poll(input_ctl_t *ic) {
    if (worker) {
        int status;
        if (waitpid(worker, &status, WNOHANG) == worker) {
            worker = 0;
            unlink(AVC_REQUEST);
            if (!WIFEXITED(status) || WEXITSTATUS(status)) {
                unlink(AVC_STATUS);
                if (fallback && !g_stop)
                    record_control(ic, 1, 1);
            }
        } else if (now_us() - started > 4000000 && access(AVC_STATUS, F_OK)) {
            kill(worker, now_us() - started > 6000000 ? SIGKILL : SIGTERM);
        }
    }
    int fd = open(DVR_COMMAND, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return;
    char cmd[32] = {0};
    ssize_t n = read(fd, cmd, sizeof cmd - 1);
    close(fd);
    unlink(DVR_COMMAND);
    if (n > 0) {
        int mode = strstr(cmd, "avi") ? 1 : strstr(cmd, "mp4-osd") ? 4 : strstr(cmd, "mp4") ? 3 : 0;
        if (!strncmp(cmd, "stop", 4))
            record_control(ic, 0, mode);
        else if (!strncmp(cmd, "start", 5))
            record_control(ic, 1, mode);
        else if (!strncmp(cmd, "toggle", 6))
            record_control(ic, !worker && !avi_active, mode);
    }
}
/* The launcher attaches the DJI UI with the input guard only once the stream
 * is healthy, while this renderer is already running: the lease appears and
 * mod_n3_menu.so answers with the same token. From then on the renderer keeps
 * the lease fresh and returns to O4 if the acknowledgement goes stale.
 * Without a matching lease and ack this is a legacy (UI stopped) session. */
static int guard_on;
static int guard_matched(void) {
    char lease[96], ack[96];
    int fd = open(AVC_LEASE, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t nl = read(fd, lease, sizeof lease);
    close(fd);
    if ((fd = open(AVC_ACK, O_RDONLY | O_CLOEXEC)) < 0)
        return 0;
    ssize_t na = read(fd, ack, sizeof ack);
    close(fd);
    return nl > 0 && nl == na && !memcmp(lease, ack, (size_t)nl);
}
static int guard_alive(void) {
    uint64_t now = now_us();
    if (now < guard_check)
        return 1;
    guard_check = now + 500000;
    if (!guard_on) {
        if (!guard_matched())
            return 1;
        guard_on = 1;
        fprintf(stderr, "UI guard attached\n");
    }
    struct stat st;
    if (stat(AVC_ACK, &st) || time(NULL) - st.st_mtime > 3 || utimensat(AT_FDCWD, AVC_LEASE, NULL, 0)) {
        fprintf(stderr, "UI guard lost; returning to O4\n");
        return 0;
    }
    return 1;
}
