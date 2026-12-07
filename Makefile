# Crop-Guardians build. Core is C17 and must compile cleanly with -Wall -Wextra -Werror.

CC      ?= gcc
CSTD    := -std=c17
WARN    := -Wall -Wextra -Werror
CFLAGS  ?= -O2 -g
CPPFLAGS += -D_POSIX_C_SOURCE=200809L -Isrc
ALL_CFLAGS = $(CSTD) $(WARN) $(CFLAGS)
LDLIBS_HW := -lgpiod

BUILD := build

# Core: logic, storage, clock, and the pipeline. None of it reaches a GPIO
# backend except through a gpio_backend passed in. Software-only tests link only these.
LOGIC_SRCS := src/hcsr04.c src/pir.c src/csv.c src/metrics.c src/csv_store.c \
              src/mono_clock.c src/pipeline.c src/latency_match.c \
              src/investigate.c src/classify.c src/runlog.c src/monitor.c \
              src/ipc.c src/procstat.c src/sensor.c src/soakcheck.c
# Scripted GPIO backend for mocked-hardware tests.
MOCK_SRCS  := src/gpio_mock.c
# Real-hardware backend (needs libgpiod-dev).
HW_SRCS    := src/gpio_libgpiod.c
# Standalone camera capture (Phase 7): runs rpicam-* as child processes.
# Independent of GPIO and libgpiod; reuses only mono_clock.
CAM_SRCS   := src/camera.c src/proc.c src/camera_run.c
# Frame extraction (Phase 8, slice 1): runs ffmpeg as a child process.
# Reuses proc.c and camera.c's directory checks; independent of detection.
FRAMES_SRCS := src/frames.c src/frames_run.c
# Visual features of extracted frames (Phase 8, slice 2): pure C + libm,
# no image libraries, no classifier. (Named imgfeat.* because src/features.h
# would shadow glibc's <features.h> under -Isrc.)
IMGFEAT_SRCS := src/imgfeat.c
# Feature evaluation against hand labels (Phase 8, slice 3): pure C + libm.
FEVAL_SRCS := src/feval.c
# Integration (slice 1): crop_guard --investigate supervises crop_investigate,
# which records (camera_run), extracts frames (frames_run), computes Sauvola
# features (imgfeat) and applies the provisional rule (classify).
INV_RUN_OBJS := $(BUILD)/investigator.o $(BUILD)/proc.o $(BUILD)/supervisor.o \
                $(BUILD)/guard_multi.o
WORKER_OBJS  := $(BUILD)/investigate_main.o $(CAM_SRCS:src/%.c=$(BUILD)/%.o) \
                $(FRAMES_SRCS:src/%.c=$(BUILD)/%.o) $(BUILD)/imgfeat.o $(BUILD)/classify.o \
                $(BUILD)/mono_clock.o

LOGIC_OBJS := $(LOGIC_SRCS:src/%.c=$(BUILD)/%.o)
MOCK_OBJS  := $(MOCK_SRCS:src/%.c=$(BUILD)/%.o)
HW_OBJS    := $(HW_SRCS:src/%.c=$(BUILD)/%.o)
CAM_OBJS   := $(CAM_SRCS:src/%.c=$(BUILD)/%.o) $(BUILD)/mono_clock.o
FRAMES_OBJS := $(FRAMES_SRCS:src/%.c=$(BUILD)/%.o) $(BUILD)/proc.o $(BUILD)/camera.o \
               $(BUILD)/mono_clock.o
TEST_HDRS  := $(wildcard src/*.h) $(wildcard tests/*.h tests/mock/*.h)

UNIT_TESTS := $(patsubst tests/unit/%.c,$(BUILD)/tests/unit/%,$(wildcard tests/unit/*.c))
MOCK_TESTS := $(patsubst tests/mock/%.c,$(BUILD)/tests/mock/%,$(wildcard tests/mock/*.c))

.PHONY: all tools test test-unit test-mock check-flags bench transcripts clean

all: $(BUILD)/crop_guard $(BUILD)/crop_cam $(BUILD)/crop_frames $(BUILD)/crop_features $(BUILD)/crop_feval \
     $(BUILD)/crop_investigate $(BUILD)/crop_sensor $(BUILD)/crop_soakcheck tools

# Latency benchmark tools (Phase 5); see tools/bench.sh.
tools: $(BUILD)/tools/stimulus $(BUILD)/tools/analyze

$(BUILD)/tools/stimulus: tools/stimulus.c $(HW_OBJS) $(wildcard src/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(HW_OBJS) $(LDLIBS_HW)

$(BUILD)/tools/analyze: tools/analyze.c $(LOGIC_OBJS) $(wildcard src/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(LOGIC_OBJS)

$(BUILD)/crop_guard: $(BUILD)/main.o $(LOGIC_OBJS) $(MOCK_OBJS) $(HW_OBJS) $(INV_RUN_OBJS)
	$(CC) $(ALL_CFLAGS) -o $@ $^ $(LDLIBS_HW)

$(BUILD)/crop_investigate: $(WORKER_OBJS)
	$(CC) $(ALL_CFLAGS) -o $@ $^ -lm

$(BUILD)/crop_cam: $(BUILD)/cam_main.o $(CAM_OBJS)
	$(CC) $(ALL_CFLAGS) -o $@ $^

$(BUILD)/crop_frames: $(BUILD)/frames_main.o $(FRAMES_OBJS)
	$(CC) $(ALL_CFLAGS) -o $@ $^

$(BUILD)/crop_features: $(BUILD)/imgfeat_main.o $(BUILD)/imgfeat.o
	$(CC) $(ALL_CFLAGS) -o $@ $^ -lm

# Soak-run checker (slice 4): pure logic in src/soakcheck.c.
$(BUILD)/crop_soakcheck: tools/soak_check.c $(LOGIC_OBJS) $(wildcard src/*.h)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(LOGIC_OBJS)

# Sensor process (slice 3, Mechanism E), started and supervised by crop_guard.
$(BUILD)/crop_sensor: $(BUILD)/sensor_main.o $(LOGIC_OBJS) $(HW_OBJS)
	$(CC) $(ALL_CFLAGS) -o $@ $^ $(LDLIBS_HW)

$(BUILD)/crop_feval: $(BUILD)/feval_main.o $(BUILD)/feval.o
	$(CC) $(ALL_CFLAGS) -o $@ $^ -lm

$(BUILD)/%.o: src/%.c $(wildcard src/*.h) | $(BUILD)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -c -o $@ $<

# Software-only tests: pure logic, no GPIO at all (not even the mock).
$(BUILD)/tests/unit/%: tests/unit/%.c $(LOGIC_OBJS) $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(LOGIC_OBJS)

# Mocked-hardware tests: run against the scripted mock backend.
$(BUILD)/tests/mock/%: tests/mock/%.c $(LOGIC_OBJS) $(MOCK_OBJS) $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(LOGIC_OBJS) $(MOCK_OBJS)

# Camera tests (Phase 7) link the camera objects; these explicit rules take
# precedence over the pattern rules above. test_camera_proc runs a fake
# rpicam utility (tests/mock/fakes/fake_rpicam.c) instead of the camera.
$(BUILD)/tests/unit/test_camera: tests/unit/test_camera.c $(BUILD)/camera.o $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(BUILD)/camera.o

$(BUILD)/tests/mock/fakes/fake_rpicam: tests/mock/fakes/fake_rpicam.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $<

$(BUILD)/tests/mock/test_camera_proc: tests/mock/test_camera_proc.c $(CAM_OBJS) \
		$(BUILD)/tests/mock/fakes/fake_rpicam $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(CAM_OBJS)

# Frame-extraction tests (Phase 8, slice 1); test_frames_proc runs a fake
# ffmpeg (tests/mock/fakes/fake_ffmpeg.c) instead of the real one.
$(BUILD)/tests/unit/test_frames: tests/unit/test_frames.c $(BUILD)/frames.o $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(BUILD)/frames.o

$(BUILD)/tests/mock/fakes/fake_ffmpeg: tests/mock/fakes/fake_ffmpeg.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $<

$(BUILD)/tests/mock/test_frames_proc: tests/mock/test_frames_proc.c $(FRAMES_OBJS) \
		$(BUILD)/tests/mock/fakes/fake_ffmpeg $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(FRAMES_OBJS)

# Feature-extraction tests (Phase 8, slice 2): synthetic images, software-only.
$(BUILD)/tests/unit/test_imgfeat: tests/unit/test_imgfeat.c $(BUILD)/imgfeat.o $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(BUILD)/imgfeat.o -lm

# Feature-evaluation tests (Phase 8, slice 3): synthetic labels and samples.
$(BUILD)/tests/unit/test_feval: tests/unit/test_feval.c $(BUILD)/feval.o $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(BUILD)/feval.o -lm

# Integration (slice 1): the real pipeline + runner over the mock GPIO, with a
# fake worker (tests/mock/fakes/fake_investigate.c) instead of crop_investigate.
$(BUILD)/tests/mock/fakes/fake_investigate: tests/mock/fakes/fake_investigate.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $<

$(BUILD)/tests/mock/test_investigation: tests/mock/test_investigation.c $(LOGIC_OBJS) \
		$(MOCK_OBJS) $(INV_RUN_OBJS) $(BUILD)/tests/mock/fakes/fake_investigate $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(LOGIC_OBJS) $(MOCK_OBJS) $(INV_RUN_OBJS)

# Logging (slice 2): system log, monitor and event ids over the mock GPIO,
# with the same fake worker.
$(BUILD)/tests/mock/test_logging: tests/mock/test_logging.c $(LOGIC_OBJS) \
		$(MOCK_OBJS) $(INV_RUN_OBJS) $(BUILD)/tests/mock/fakes/fake_investigate $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(LOGIC_OBJS) $(MOCK_OBJS) $(INV_RUN_OBJS)

# Worker frame retention (slice 4): the real crop_investigate with the fake
# camera and fake ffmpeg.
$(BUILD)/tests/mock/test_worker_frames: tests/mock/test_worker_frames.c $(BUILD)/proc.o $(BUILD)/mono_clock.o \
		$(BUILD)/crop_investigate $(BUILD)/tests/mock/fakes/fake_rpicam \
		$(BUILD)/tests/mock/fakes/fake_ffmpeg $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(BUILD)/proc.o $(BUILD)/mono_clock.o

# Supervision (slice 3): the real supervisor and multi-process loop, with a
# fake sensor process (tests/mock/fakes/fake_sensor.c) instead of crop_sensor.
$(BUILD)/tests/mock/fakes/fake_sensor: tests/mock/fakes/fake_sensor.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $<

$(BUILD)/tests/mock/test_supervise: tests/mock/test_supervise.c $(LOGIC_OBJS) \
		$(MOCK_OBJS) $(INV_RUN_OBJS) $(BUILD)/tests/mock/fakes/fake_sensor $(TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) -o $@ $< $(LOGIC_OBJS) $(MOCK_OBJS) $(INV_RUN_OBJS)

test: test-unit test-mock

test-unit: $(UNIT_TESTS)
	@for t in $^; do echo "[software-only] $$t"; $$t || exit 1; done

test-mock: $(MOCK_TESTS)
	@for t in $^; do echo "[mocked-hw] $$t"; $$t || exit 1; done

# Interrupt vs. polling benchmark on real hardware (needs the GPIO5->GPIO6 jumper).
bench: all
	tools/bench.sh

# Copy raw Claude Code session transcripts into transcripts/ (unmodified).
transcripts:
	tools/save_transcripts.sh

# Full rebuild from scratch; any warning fails because of -Werror.
check-flags: clean
	$(MAKE) all test

$(BUILD):
	@mkdir -p $@

clean:
	rm -rf $(BUILD)
