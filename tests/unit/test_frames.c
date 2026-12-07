/* Software-only: frame-extraction argv, naming, input checks and frame
 * counting. No process is started; files live under a mkdtemp() directory. */
#include "../test_util.h"
#include "frames.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char tmpdir[64];

static void write_file(const char *path, const void *data, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    if (fd < 0)
        return;
    CHECK(write(fd, data, n) == (ssize_t)n);
    close(fd);
}

static int find_arg(char *argv[], int argc, const char *s)
{
    for (int i = 0; i < argc; i++)
        if (strcmp(argv[i], s) == 0)
            return i;
    return -1;
}

static void test_argv_interval(void)
{
    fr_config c;
    fr_config_default(&c);
    char *argv[40], bufs[2048];
    int argc = fr_build_argv(&c, "data/video/a.h264", "data/frames/run.part", argv, 40, bufs,
                             sizeof bufs);
    CHECK(argc > 0);
    if (argc <= 0)
        return;
    CHECK(argv[argc] == NULL);
    CHECK(strcmp(argv[0], "ffmpeg") == 0);
    CHECK(find_arg(argv, argc, "-n") > 0);
    CHECK(find_arg(argv, argc, "-nostdin") > 0);
    int f = find_arg(argv, argc, "-framerate");
    CHECK(f > 0 && strcmp(argv[f + 1], "30") == 0);
    int i = find_arg(argv, argc, "-i");
    CHECK(i > 0 && strcmp(argv[i + 1], "file:data/video/a.h264") == 0);
    int vf = find_arg(argv, argc, "-vf");
    CHECK(vf > 0 && strcmp(argv[vf + 1], "fps=1000/1000,scale=640:-2") == 0);
    CHECK(strcmp(argv[argc - 1], "file:data/frames/run.part/frame_%06d.ppm") == 0);

    /* MP4 input: no forced frame rate. JPG output, no scaling, 250 ms. */
    c.format = FR_FMT_JPG;
    c.width = 0;
    c.interval_ms = 250;
    argc = fr_build_argv(&c, "clip.MP4", "out", argv, 40, bufs, sizeof bufs);
    CHECK(argc > 0 && find_arg(argv, argc, "-framerate") < 0);
    vf = find_arg(argv, argc, "-vf");
    CHECK(vf > 0 && strcmp(argv[vf + 1], "fps=1000/250") == 0);
    CHECK(strcmp(argv[argc - 1], "file:out/frame_%06d.jpg") == 0);
}

static void test_argv_every_n_and_injection(void)
{
    fr_config c;
    fr_config_default(&c);
    c.sample = FR_SAMPLE_EVERY_N;
    c.every_n = 15;
    char *argv[40], bufs[2048];
    int argc = fr_build_argv(&c, "x.264", "o", argv, 40, bufs, sizeof bufs);
    CHECK(argc > 0);
    int vf = find_arg(argv, argc, "-vf");
    CHECK(vf > 0 && strcmp(argv[vf + 1], "select=not(mod(n\\,15)),scale=640:-2") == 0);
    int fm = find_arg(argv, argc, "-fps_mode");
    CHECK(fm > 0 && strcmp(argv[fm + 1], "passthrough") == 0);

    /* Shell metacharacters and protocol-like names stay one plain argument. */
    fr_config_default(&c);
    const char *evil = "a b;$(rm -rf x)|http:x.h264";
    argc = fr_build_argv(&c, evil, "o", argv, 40, bufs, sizeof bufs);
    int i = find_arg(argv, argc, "-i");
    CHECK(i > 0 && strncmp(argv[i + 1], "file:", 5) == 0 && strcmp(argv[i + 1] + 5, evil) == 0);
}

static void test_argv_rejects(void)
{
    fr_config c;
    char *argv[40], bufs[2048];
    fr_config_default(&c);
    c.interval_ms = 0;
    CHECK(fr_build_argv(&c, "v", "o", argv, 40, bufs, sizeof bufs) == -1);
    fr_config_default(&c);
    c.sample = FR_SAMPLE_EVERY_N;
    c.every_n = 0;
    CHECK(fr_build_argv(&c, "v", "o", argv, 40, bufs, sizeof bufs) == -1);
    fr_config_default(&c);
    c.width = 8;
    CHECK(fr_build_argv(&c, "v", "o", argv, 40, bufs, sizeof bufs) == -1);
    fr_config_default(&c);
    CHECK(fr_build_argv(&c, "", "o", argv, 40, bufs, sizeof bufs) == -1);
    CHECK(fr_build_argv(&c, "v", "", argv, 40, bufs, sizeof bufs) == -1);
    CHECK(fr_build_argv(&c, "v", "o", argv, 5, bufs, sizeof bufs) == -1);
    CHECK(fr_build_argv(&c, "v", "o", argv, 40, bufs, 20) == -1);
}

static void test_names(void)
{
    char out[64];
    CHECK(fr_video_stem("data/video/cam_20261206T234802_000.h264", out, sizeof out) == 0);
    CHECK(strcmp(out, "cam_20261206T234802_000") == 0);
    CHECK(fr_video_stem("clip", out, sizeof out) == 0 && strcmp(out, "clip") == 0);
    CHECK(fr_video_stem("dir/.hidden", out, sizeof out) == 0 && strcmp(out, ".hidden") == 0);
    CHECK(fr_video_stem("dir/", out, sizeof out) == -1);
    CHECK(fr_video_stem("averyveryverylongname.h264", out, 8) == -1);

    struct tm t = {.tm_year = 2026 - 1900, .tm_mon = 11, .tm_mday = 7,
                   .tm_hour = 10, .tm_min = 15, .tm_sec = 0};
    char buf[128];
    CHECK(fr_run_dir_name(buf, sizeof buf, "data/frames", "cam_x", &t, 1) == 0);
    CHECK(strcmp(buf, "data/frames/cam_x_20261207T101500_001") == 0);
    CHECK(fr_run_dir_name(buf, 10, "data/frames", "cam_x", &t, 0) == -1);
    CHECK(fr_run_dir_name(buf, sizeof buf, "d", "s", &t, 1000) == -1);

    CHECK(fr_is_raw_h264("a.h264") && fr_is_raw_h264("A.H264") && fr_is_raw_h264("b.264"));
    CHECK(!fr_is_raw_h264("c.mp4") && !fr_is_raw_h264("h264"));
}

static void test_check_input(void)
{
    char p[160];
    uint64_t bytes;
    int err;

    snprintf(p, sizeof p, "%s/missing.h264", tmpdir);
    CHECK(fr_check_input(p, &bytes, &err) == FR_ERR_INPUT_MISSING && err == ENOENT);

    snprintf(p, sizeof p, "%s/empty.h264", tmpdir);
    write_file(p, "", 0);
    CHECK(fr_check_input(p, &bytes, &err) == FR_ERR_INPUT_EMPTY && bytes == 0);

    CHECK(fr_check_input(tmpdir, &bytes, &err) == FR_ERR_INPUT_UNREADABLE && err == EISDIR);

    snprintf(p, sizeof p, "%s/ok.h264", tmpdir);
    write_file(p, "\0\0\0\1data", 8);
    CHECK(fr_check_input(p, &bytes, &err) == FR_OK && bytes == 8);

    if (geteuid() != 0) {
        snprintf(p, sizeof p, "%s/secret.h264", tmpdir);
        write_file(p, "x", 1);
        CHECK(chmod(p, 0000) == 0);
        CHECK(fr_check_input(p, &bytes, &err) == FR_ERR_INPUT_UNREADABLE && err == EACCES);
        chmod(p, 0644);
    }
    CHECK(fr_check_input("", &bytes, &err) == FR_ERR_ARGS);
}

static void test_count(void)
{
    char d[160], p[200];
    snprintf(d, sizeof d, "%s/run", tmpdir);
    CHECK(mkdir(d, 0755) == 0);
    const char *good[] = {"frame_000001.ppm", "frame_000002.ppm", "frame_1234567.ppm"};
    const char *bad[] = {"ffmpeg.log", "frame_000003.jpg", "frame_.ppm", "frame_00001.ppm.tmp",
                         "xframe_000004.ppm"};
    for (size_t i = 0; i < 3; i++) {
        snprintf(p, sizeof p, "%s/%s", d, good[i]);
        write_file(p, "P6", 2);
    }
    for (size_t i = 0; i < 5; i++) {
        snprintf(p, sizeof p, "%s/%s", d, bad[i]);
        write_file(p, "P6", 2);
    }
    snprintf(p, sizeof p, "%s/frame_000009.ppm", d);
    write_file(p, "", 0); /* empty frame does not count */
    CHECK(fr_count_frames(d, FR_FMT_PPM) == 3);
    CHECK(fr_count_frames(d, FR_FMT_JPG) == 1);
    snprintf(p, sizeof p, "%s/nope", tmpdir);
    CHECK(fr_count_frames(p, FR_FMT_PPM) == -1);
}

static void test_status_strings(void)
{
    for (int s = FR_OK; s <= FR_ERR_SAVE; s++) {
        const char *str = fr_status_str((fr_status)s);
        CHECK(str && *str && strcmp(str, "unknown status") != 0);
    }
    CHECK(strcmp(fr_status_str((fr_status)999), "unknown status") == 0);
}

static void remove_tree(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[512];
    while (d && (e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode))
            remove_tree(p);
        else
            unlink(p);
    }
    if (d)
        closedir(d);
    rmdir(dir);
}

int main(void)
{
    snprintf(tmpdir, sizeof tmpdir, "/tmp/test_frames_XXXXXX");
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 1;
    }
    test_argv_interval();
    test_argv_every_n_and_injection();
    test_argv_rejects();
    test_names();
    test_check_input();
    test_count();
    test_status_strings();
    if (!test_failures)
        remove_tree(tmpdir);
    else
        fprintf(stderr, "test_frames: files kept in %s\n", tmpdir);
    TEST_DONE("test_frames");
}
