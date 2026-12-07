/* The real crop_investigate worker (slice 4: --frames=keep|delete), run as a
 * child process with the fake camera and fake ffmpeg, so no hardware is used.
 * Checks that frames are deleted only with --frames=delete, the video is
 * always kept, and the verdict is the same either way. */
#include "../test_util.h"
#include "proc.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define WORKER "build/crop_investigate"
#define FAKE_CAM "build/tests/mock/fakes/fake_rpicam"
#define FAKE_FFMPEG "build/tests/mock/fakes/fake_ffmpeg"

typedef struct {
    int  status;
    char *out;
    int  ppm, h264, other; /* files found under the run's directories */
} worker_run;

static void count_files(const char *dir, worker_run *w)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char p[512];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            count_files(p, w);
            continue;
        }
        size_t n = strlen(e->d_name);
        if (n > 4 && strcmp(e->d_name + n - 4, ".ppm") == 0)
            w->ppm++;
        else if (n > 5 && strcmp(e->d_name + n - 5, ".h264") == 0)
            w->h264++;
        else
            w->other++;
    }
    closedir(d);
}

static void remove_tree(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        char p[512];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode))
            remove_tree(p);
        else
            unlink(p);
    }
    closedir(d);
    rmdir(dir);
}

static void run_worker(const char *frames_opt, const char *ffmpeg_mode, worker_run *w)
{
    memset(w, 0, sizeof *w);
    char dir[] = "build/tests/workerXXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char vdir[64], fdir[64], outp[64], vopt[80], fopt[80];
    snprintf(vdir, sizeof vdir, "%s/video", dir);
    snprintf(fdir, sizeof fdir, "%s/frames", dir);
    snprintf(outp, sizeof outp, "%s/out.txt", dir);
    snprintf(vopt, sizeof vopt, "--video-dir=%s", vdir);
    snprintf(fopt, sizeof fopt, "--frames-dir=%s", fdir);
    setenv("FAKE_FFMPEG_MODE", ffmpeg_mode, 1);
    setenv("FAKE_FFMPEG_FRAMES", "4", 1);
    char *argv[] = {WORKER, "--clip-s=1", vopt, fopt, "--vid-bin=" FAKE_CAM,
                    "--ffmpeg-bin=" FAKE_FFMPEG, (char *)frames_opt, NULL};
    int fd = open(outp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    pid_t pid;
    int exec_err;
    CHECK(fd >= 0 && proc_spawn(argv, fd, &pid, &exec_err) == 0);
    close(fd);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0)
        ;
    w->status = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    w->out = read_file(outp);
    count_files(vdir, w);
    count_files(fdir, w);
    remove_tree(dir);
}

int main(void)
{
    worker_run k, d, e, def;

    run_worker("--frames=keep", "ok", &k);
    CHECK(k.status == 0 && k.out && strstr(k.out, "result.status=ok\n"));
    CHECK(k.ppm == 4 && k.h264 == 1);
    CHECK(!strstr(k.out, "frames_deleted"));

    run_worker("--frames=delete", "ok", &d);
    CHECK(d.status == 0 && d.out && strstr(d.out, "result.status=ok\n"));
    CHECK(d.ppm == 0 && d.h264 == 1); /* frames gone, video kept */
    CHECK(strstr(d.out, "frames_deleted=4 of 4"));
    /* Same classification either way (the verdict is computed first). */
    const char *vk = k.out ? strstr(k.out, "result.verdict=") : NULL;
    const char *vd = d.out ? strstr(d.out, "result.verdict=") : NULL;
    CHECK(vk && vd && strncmp(vk, vd, strcspn(vk, "\n")) == 0);

    /* Default is keep (standalone behaviour unchanged). */
    run_worker("--clip-s=1", "ok", &def);
    CHECK(def.status == 0 && def.ppm == 4);

    /* Extraction failed: nothing classified, nothing deleted, error status. */
    run_worker("--frames=delete", "zero", &e);
    CHECK(e.status != 0 && e.out && strstr(e.out, "result.status=frames_error"));
    CHECK(!strstr(e.out, "frames_deleted") && e.h264 == 1);

    /* Frames extracted but none readable: features_error, and the frames are
     * kept for diagnosis (only classified frames are deleted). */
    worker_run fe;
    run_worker("--frames=delete", "badppm", &fe);
    CHECK(fe.status != 0 && fe.out && strstr(fe.out, "result.status=features_error"));
    CHECK(fe.ppm == 4 && !strstr(fe.out, "frames_deleted"));
    free(fe.out);

    /* An unknown --frames value is an argument error. */
    worker_run bad;
    run_worker("--frames=maybe", "ok", &bad);
    CHECK(bad.status != 0 && bad.out && strstr(bad.out, "result.status=args_error"));
    CHECK(bad.h264 == 0);

    free(k.out);
    free(d.out);
    free(def.out);
    free(e.out);
    free(bad.out);
    TEST_DONE("test_worker_frames");
}
