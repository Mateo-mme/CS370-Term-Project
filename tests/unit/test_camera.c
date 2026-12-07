/* Software-only: camera argument building, filenames, list-cameras parsing,
 * directory checks and file validation. No process is started and no camera
 * is used; files are created under a mkdtemp() directory. */
#include "../test_util.h"
#include "camera.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char REAL_LIST[] =
    "Available cameras\n"
    "-----------------\n"
    "0 : ov5647 [2592x1944 10-bit GBRG] (/base/soc/i2c0mux/i2c@1/ov5647@36)\n"
    "    Modes: 'SGBRG10_CSI2P' : 640x480 [62.50 fps - (16, 0)/2560x1920 crop]\n"
    "                             1296x972 [46.34 fps - (0, 0)/2592x1944 crop]\n"
    "                             1920x1080 [32.81 fps - (348, 434)/1928x1080 crop]\n"
    "                             2592x1944 [15.63 fps - (0, 0)/2592x1944 crop]\n";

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

static void test_argv(void)
{
    cam_config c;
    cam_config_default(&c);
    char *argv[48], bufs[1024];
    int argc = cam_build_record_argv(&c, 5000, "out.h264.part", argv, 48, bufs, sizeof bufs);
    CHECK(argc > 0);
    if (argc <= 0)
        return;
    CHECK(argv[argc] == NULL);
    CHECK(strcmp(argv[0], "rpicam-vid") == 0);
    int t = find_arg(argv, argc, "-t");
    CHECK(t > 0 && strcmp(argv[t + 1], "5000") == 0);
    int o = find_arg(argv, argc, "-o");
    CHECK(o > 0 && strcmp(argv[o + 1], "out.h264.part") == 0);
    CHECK(find_arg(argv, argc, "-n") > 0);
    CHECK(find_arg(argv, argc, "h264") > 0);
    CHECK(find_arg(argv, argc, "--inline") > 0);
    CHECK(find_arg(argv, argc, "1296") > 0 && find_arg(argv, argc, "972") > 0);

    /* A path with spaces and shell metacharacters stays one argument. */
    argc = cam_build_record_argv(&c, 1, "a b;$(rm -rf x)", argv, 48, bufs, sizeof bufs);
    CHECK(argc > 0 && strcmp(argv[argc - 1], "a b;$(rm -rf x)") == 0);

    c.format = CAM_FMT_MP4;
    argc = cam_build_record_argv(&c, 1000, "x.mp4", argv, 48, bufs, sizeof bufs);
    CHECK(argc > 0 && find_arg(argv, argc, "libav") > 0 && find_arg(argv, argc, "mp4") > 0);

    cam_config_default(&c);
    CHECK(cam_build_record_argv(&c, 0, "x", argv, 48, bufs, sizeof bufs) == -1);
    CHECK(cam_build_record_argv(&c, CAM_MAX_DURATION_MS + 1, "x", argv, 48, bufs,
                                sizeof bufs) == -1);
    CHECK(cam_build_record_argv(&c, 1000, "", argv, 48, bufs, sizeof bufs) == -1);
    CHECK(cam_build_record_argv(&c, 1000, "x", argv, 4, bufs, sizeof bufs) == -1);
    CHECK(cam_build_record_argv(&c, 1000, "x", argv, 48, bufs, 16) == -1);
    c.fps = 0;
    CHECK(cam_build_record_argv(&c, 1000, "x", argv, 48, bufs, sizeof bufs) == -1);
}

static void test_filename(void)
{
    struct tm t = {.tm_year = 2026 - 1900, .tm_mon = 11, .tm_mday = 6,
                   .tm_hour = 21, .tm_min = 5, .tm_sec = 9};
    char buf[128];
    CHECK(cam_make_filename(buf, sizeof buf, "data/video", &t, 3, CAM_FMT_H264) == 0);
    CHECK(strcmp(buf, "data/video/cam_20261206T210509_003.h264") == 0);
    CHECK(cam_make_filename(buf, sizeof buf, "d", &t, 0, CAM_FMT_MP4) == 0);
    CHECK(strcmp(buf, "d/cam_20261206T210509_000.mp4") == 0);
    CHECK(cam_make_filename(buf, 10, "data/video", &t, 0, CAM_FMT_H264) == -1);
    CHECK(cam_make_filename(buf, sizeof buf, "d", &t, 1000, CAM_FMT_H264) == -1);
}

static void test_parse_list(void)
{
    CHECK(cam_parse_list_cameras(REAL_LIST, 0) == 1);
    CHECK(cam_parse_list_cameras(REAL_LIST, 1) == 0);
    CHECK(cam_parse_list_cameras(REAL_LIST, 1296) == 0); /* a mode line, not a camera */
    CHECK(cam_parse_list_cameras("No cameras available!\n", 0) == 0);
    CHECK(cam_parse_list_cameras("", 0) == -1);
    CHECK(cam_parse_list_cameras("ERROR: something broke\n", 0) == -1);
    CHECK(cam_parse_list_cameras(NULL, 0) == -1);
    CHECK(cam_parse_list_cameras("Available cameras\n-----------------\n"
                                 "0 : imx219 [..]\n1 : ov5647 [..]\n", 1) == 1);
}

static void test_check_dir(void)
{
    char path[160];
    int err;

    CHECK(cam_check_dir(tmpdir, false, 1, &err) == CAM_OK && err == 0);

    snprintf(path, sizeof path, "%s/missing", tmpdir);
    CHECK(cam_check_dir(path, false, 1, &err) == CAM_ERR_DIR_MISSING && err == ENOENT);

    snprintf(path, sizeof path, "%s/made/deeper", tmpdir);
    CHECK(cam_check_dir(path, true, 1, &err) == CAM_OK);
    struct stat st;
    CHECK(stat(path, &st) == 0 && S_ISDIR(st.st_mode));

    snprintf(path, sizeof path, "%s/plainfile", tmpdir);
    write_file(path, "x", 1);
    CHECK(cam_check_dir(path, false, 1, &err) == CAM_ERR_DIR_UNWRITABLE && err == ENOTDIR);

    CHECK(cam_check_dir(tmpdir, false, UINT64_MAX, &err) == CAM_ERR_NO_SPACE && err == ENOSPC);
    CHECK(cam_check_dir("", false, 1, &err) == CAM_ERR_ARGS);

    if (geteuid() != 0) { /* root ignores permission bits */
        snprintf(path, sizeof path, "%s/readonly", tmpdir);
        CHECK(mkdir(path, 0555) == 0);
        CHECK(cam_check_dir(path, false, 1, &err) == CAM_ERR_DIR_UNWRITABLE && err == EACCES);
        rmdir(path);
    }
}

static void test_validate(void)
{
    char path[160];
    uint64_t bytes;
    int err;

    snprintf(path, sizeof path, "%s/none.h264", tmpdir);
    CHECK(cam_validate_file(path, CAM_FMT_H264, &bytes, &err) == CAM_ERR_EMPTY && err == ENOENT);

    snprintf(path, sizeof path, "%s/empty.h264", tmpdir);
    write_file(path, "", 0);
    CHECK(cam_validate_file(path, CAM_FMT_H264, &bytes, &err) == CAM_ERR_EMPTY && bytes == 0);

    snprintf(path, sizeof path, "%s/text.h264", tmpdir);
    write_file(path, "not a video", 11);
    CHECK(cam_validate_file(path, CAM_FMT_H264, &bytes, &err) == CAM_ERR_INVALID && bytes == 11);

    static const unsigned char h264_4[] = {0, 0, 0, 1, 0x27, 0x64, 0, 0x28};
    snprintf(path, sizeof path, "%s/ok4.h264", tmpdir);
    write_file(path, h264_4, sizeof h264_4);
    CHECK(cam_validate_file(path, CAM_FMT_H264, &bytes, &err) == CAM_OK && bytes == 8);
    CHECK(cam_validate_file(path, CAM_FMT_MP4, &bytes, &err) == CAM_ERR_INVALID);

    static const unsigned char h264_3[] = {0, 0, 1, 0x67, 0x42};
    snprintf(path, sizeof path, "%s/ok3.h264", tmpdir);
    write_file(path, h264_3, sizeof h264_3);
    CHECK(cam_validate_file(path, CAM_FMT_H264, &bytes, &err) == CAM_OK);

    static const unsigned char mp4[] = {0, 0, 0, 0x20, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm'};
    snprintf(path, sizeof path, "%s/ok.mp4", tmpdir);
    write_file(path, mp4, sizeof mp4);
    CHECK(cam_validate_file(path, CAM_FMT_MP4, &bytes, &err) == CAM_OK && bytes == 12);
    CHECK(cam_validate_file(path, CAM_FMT_H264, &bytes, &err) == CAM_ERR_INVALID);
}

static void test_status_strings(void)
{
    for (int s = CAM_OK; s <= CAM_ERR_SAVE; s++) {
        const char *str = cam_status_str((cam_status)s);
        CHECK(str && *str && strcmp(str, "unknown status") != 0);
    }
    CHECK(strcmp(cam_status_str((cam_status)999), "unknown status") == 0);
}

int main(void)
{
    snprintf(tmpdir, sizeof tmpdir, "/tmp/test_camera_XXXXXX");
    const char *base = getenv("TMPDIR");
    if (base && strlen(base) < 40)
        snprintf(tmpdir, sizeof tmpdir, "%s/test_camera_XXXXXX", base);
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 1;
    }
    test_argv();
    test_filename();
    test_parse_list();
    test_check_dir();
    test_validate();
    test_status_strings();
    /* Leave tmpdir for inspection only on failure. */
    if (!test_failures) {
        char cmd_dirs[][32] = {"made/deeper", "made"};
        char p[160];
        const char *files[] = {"plainfile", "empty.h264", "text.h264", "ok4.h264", "ok3.h264",
                               "ok.mp4"};
        for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
            snprintf(p, sizeof p, "%s/%s", tmpdir, files[i]);
            unlink(p);
        }
        for (size_t i = 0; i < 2; i++) {
            snprintf(p, sizeof p, "%s/%s", tmpdir, cmd_dirs[i]);
            rmdir(p);
        }
        rmdir(tmpdir);
    }
    TEST_DONE("test_camera");
}
