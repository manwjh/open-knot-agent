CC ?= cc
# The same bar the board's component carries (see components/knot_core/CMakeLists.txt):
# a definition that cannot see its own declaration, a name shadowed in a nested
# scope and a prototype that says nothing about its arguments are defects on both
# sides of the port, and each build is the only place the other's are caught.
#
# Two suppressions come with the board's bar, because the host is not the chip: a
# size is 32 bits on the xtensa and 64 here, so a comparison that is sound at one
# width reads as a sign slip at the other, and a parameter a board's revision has
# stopped reading still has a name here. `-Wno-sign-compare` and
# `-Wno-unused-parameter` are what ESP-IDF's own `tools/cmake/build.cmake` says for
# the board. The third is the host's alone: the chip's gcc cannot see through the
# inlining that lets this one prove a `snprintf` may cut its argument, and the
# build that ships - the board's - keeps that warning on.
CFLAGS ?= -std=gnu11 -O2 -g -Wall -Wextra -Werror -Wshadow -Wcast-align \
          -Wstrict-prototypes -Wmissing-prototypes \
          -Wno-sign-compare -Wno-unused-parameter -Wno-format-truncation \
          -DKNOT_HOST -DKNOT_CAMERA=1 -DKNOT_FACE_SETUP=1
INCLUDES := -Iinclude -Iport/include -Isrc -Iplatform/host -Iapp/host-demo
# The expression evaluator is the one place the core earns a library - the libm
# scan below is what keeps it the only one - and the host's libm is separate from
# its libc where the board's newlib is not. A link here names it, or `expr.o` is
# unresolved; a board link does the same thing through its own component.
LIBS ?= -lm
# The one definition the build changes for a board: see `SPEECH` below.
DEFINES = -DKNOT_SPEECH=$(SPEECH)
BUILD := build

# The generated dependency files below declare targets, and whichever one is
# included first would otherwise become the goal of a bare `make`.
.DEFAULT_GOAL := all

CORE_SRC := $(wildcard src/*.c) $(wildcard src/*/*.c)
CORE_SRC := $(filter-out src/canvas/thorvg.c,$(CORE_SRC))
# The host has no microphone and no speaker: the stand-ins a board links when
# those peripherals are switched off are the honest answer here too.
HOST_SRC := $(wildcard platform/host/*.c)
DEMO_SRC := app/host-demo/main.c app/host-demo/demo_tools.c

# L0 is a health scan and the shared row table, plus `tests/python/check.py` -
# not one binary per module.
HEALTH_TEST := health

# `none.c` is the stand-in a board build links when it turns a module off. The
# host has a panel, a camera and the room for the speech path, so it builds the
# real modules by default; `make SPEECH=0` builds the six absent backends
# instead, which is the other half of the seam a board without the room uses.
SPEECH ?= 1
CORE_SRC := $(filter-out src/view/none.c src/vision/none.c,$(CORE_SRC))

ifeq ($(SPEECH),0)
SPEECH_SRC := src/asr/none.c src/voice/none.c src/transform/none.c src/meeting/none.c \
              src/tts/none.c src/translate/none.c
CORE_SRC := $(filter-out src/asr/% src/voice/% src/transform/% src/meeting/% src/tts/% \
              src/translate/%,$(CORE_SRC)) \
            $(SPEECH_SRC)
else
CORE_SRC := $(filter-out src/asr/none.c src/voice/none.c src/transform/none.c \
              src/meeting/none.c src/tts/none.c src/translate/none.c,$(CORE_SRC))
endif


# A chart expression is the one place float maths earns a library: the loop, the
# prompt and the memory path stay integer-only, and every file but the two that
# evaluate an expression is checked for a libm symbol.
INTEGER_SRC := $(filter-out src/canvas/curve.c src/canvas/expr.c,$(CORE_SRC))

SEED_C := $(BUILD)/src/prompt/seed_data.c
SEED_OBJ := $(BUILD)/src/prompt/seed_data.o
HOST_HARDWARE_SEED := platform/host/seeds/prompt/env.md

CORE_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(CORE_SRC) $(HOST_SRC)) $(SEED_OBJ)

DEMO_OBJ := $(patsubst %.c,$(BUILD)/%.o,$(DEMO_SRC))

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)

.PHONY: all run panel canvas check check-absent clean lint layer

all: $(BUILD)/host-demo

# The panel as a picture: the host's display port throws every band away, so this
# harness answers the port itself and writes the frame the presenter handed it.
# The build is the board's - same grid, inks and glyphs - which is what makes it
# a way to look at a navigation row without a board. See `PANEL` below.
PANEL_OBJ := $(filter-out $(BUILD)/platform/host/display.o,$(CORE_OBJ))

$(BUILD)/panel-preview: tools/panel-preview.c $(PANEL_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEFINES) $(INCLUDES) $^ $(LIBS) -o $@

PANEL ?= ok
PANEL_OUT ?= $(BUILD)/panel.ppm

panel: $(BUILD)/panel-preview
	./$(BUILD)/panel-preview $(PANEL) $(PANEL_OUT)

# The canvas preview needs only the scene, font and two host ports. By default it
# uses the built-in raster. Set THORVG_LIB and THORVG_CAPI to a native ThorVG 1.1.2
# static library and its CAPI include directory to exercise the optional backend.
CANVAS_PREVIEW_CC := $(CC)
CANVAS_PREVIEW_SRC := tools/canvas-preview.c src/canvas/canvas.c src/canvas/curve.c \
	src/canvas/expr.c src/canvas/image.c src/canvas/raster.c src/canvas/render.c \
	src/canvas/scene.c src/view/font.c src/view/font_data.c src/view/icon_data.c \
	platform/host/log_host.c platform/host/time_host.c
CANVAS_PREVIEW_FLAGS := $(CFLAGS) $(DEFINES) $(INCLUDES)
CANVAS_PREVIEW_LIBS :=
ifneq ($(THORVG_LIB),)
ifeq ($(THORVG_CAPI),)
$(error THORVG_CAPI must name the directory containing thorvg_capi.h)
endif
CANVAS_PREVIEW_SRC += src/canvas/thorvg.c
CANVAS_PREVIEW_FLAGS += -DKNOT_CANVAS_THORVG=1 -DKNOT_EXT_RAM_BSS= \
	-I$(THORVG_CAPI) -Wno-ignored-qualifiers -Wno-strict-prototypes
CANVAS_PREVIEW_CC := $(CXX)
CANVAS_PREVIEW_LIBS := $(THORVG_LIB) -lpthread
endif
CANVAS_PREVIEW_OBJ := $(patsubst %.c,$(BUILD)/canvas-preview-obj/%.o,$(CANVAS_PREVIEW_SRC))

$(BUILD)/canvas-preview-obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CANVAS_PREVIEW_FLAGS) -MMD -MP -c $< -o $@

$(BUILD)/canvas-preview: $(CANVAS_PREVIEW_OBJ)
	$(CANVAS_PREVIEW_CC) $^ $(CANVAS_PREVIEW_LIBS) $(LIBS) -o $@

CANVAS_SCRIPT ?= paper w; rect 100,100 500,500 r; circle 700,500 180 b
CANVAS_OUT ?= $(BUILD)/canvas.ppm

canvas: $(BUILD)/canvas-preview
	./$(BUILD)/canvas-preview "$(CANVAS_SCRIPT)" "$(CANVAS_OUT)"

$(SEED_C): tools/embed-seeds.py seeds/prompt/SOUL.md seeds/prompt/AGENTS.md \
		seeds/prompt/USER.md seeds/prompt/env.md seeds/prompt/skills.md \
		seeds/prompt/tools.md $(HOST_HARDWARE_SEED)
	@mkdir -p $(dir $@)
	python3 tools/embed-seeds.py $@ --hardware $(HOST_HARDWARE_SEED)

$(SEED_OBJ): $(SEED_C)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEFINES) $(INCLUDES) -MMD -MP -c $< -o $@

# Header dependencies are generated, not maintained by hand: a struct that grows
# must rebuild every unit that indexes into it, or stale objects agree on nothing.
$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEFINES) $(INCLUDES) -MMD -MP -c $< -o $@

$(BUILD)/host-demo: $(DEMO_OBJ) $(CORE_OBJ)
	$(CC) $(CFLAGS) $^ $(LIBS) -o $@

run: $(BUILD)/host-demo
	KNOT_LOG=2 ./$(BUILD)/host-demo

# The face layer reads the core through `include/knot/*`, never through its
# internal header or the state struct behind it: a view that opens either one
# has to be rebuilt the day the loop renames a field, and the compiler cannot
# tell it so.
layer:
	@bad=$$(grep -rnE 'knot_internal\.h|knot_core\.' src/view || true); \
	if [ -n "$$bad" ]; then \
		echo "$$bad"; \
		echo "layer: the view reaches into the core's internals"; exit 1; fi
	@echo "layer passed: the view reads the core through public headers"

# Host health scan: no board, no cable, no key.
check: layer $(BUILD)/$(HEALTH_TEST)-test $(BUILD)/journal-test $(BUILD)/turn-test \
		$(BUILD)/beat-test $(BUILD)/text-test $(BUILD)/canvas-test \
		$(BUILD)/memory-test $(BUILD)/skills-test $(BUILD)/view-test \
		$(BUILD)/view_meeting-test $(BUILD)/view_translate-test $(BUILD)/view_agenda-test \
		$(BUILD)/face_register-test \
		$(BUILD)/asr-test $(BUILD)/vision-test \
		$(BUILD)/web-test \
		$(BUILD)/op-test $(BUILD)/meeting-test $(BUILD)/app-test $(BUILD)/res-test $(BUILD)/state-test $(BUILD)/model-test \
		$(BUILD)/transform-test $(BUILD)/recorder-test $(BUILD)/vad-test \
		$(BUILD)/meeting_voice-test $(BUILD)/asr_live-test $(BUILD)/voice_queue-test $(BUILD)/voice_translate-test $(BUILD)/tts-test $(BUILD)/card-test $(BUILD)/chat-test \
		$(BUILD)/rows-test $(BUILD)/archive-test \
		$(BUILD)/meeting_summary-test $(BUILD)/agentmail-test $(BUILD)/contacts-test \
		$(BUILD)/remind-test
	@KNOT_IO_QUIET=1 ./$(BUILD)/$(HEALTH_TEST)-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/journal-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/turn-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/beat-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/text-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/op-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/meeting-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/app-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/res-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/state-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/model-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/transform-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/recorder-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/vad-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/meeting_voice-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/asr_live-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/voice_queue-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/voice_translate-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/tts-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/card-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/canvas-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/memory-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/skills-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/view-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/view_meeting-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/view_translate-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/view_agenda-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/face_register-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/asr-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/chat-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/vision-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/web-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/rows-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/archive-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/meeting_summary-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/agentmail-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/contacts-test || exit 1
	@KNOT_IO_QUIET=1 ./$(BUILD)/remind-test || exit 1
	@python3 tests/python/check.py
	@if nm -u $(CORE_OBJ) | grep -qE '_(malloc|calloc|realloc|free)$$'; then \
		echo "the core reaches for the heap"; exit 1; fi
	@if grep -rn 'KNOT_HOST\|__APPLE__\|__linux__' src include; then \
		echo "the core is conditional on the machine it was built for"; \
		echo "a platform answers that behind port/include/knot, not in src/"; \
		exit 1; fi
	@upward=$$($(CC) $(CFLAGS) $(DEFINES) $(INCLUDES) -MM $(CORE_SRC) | tr ' ' '\n' | grep -E '\.h$$' \
		| grep -vE '^(include|src|port/include)/' \
		| grep -vE '(^|/)knot_board_config\.h$$' | sort -u); \
	if [ -n "$$upward" ]; then \
		echo "the core reaches upward:"; echo "$$upward"; \
		echo "a core file includes include/, src/ and port/include/, plus the"; \
		echo "board's own config header, and nothing else"; \
		exit 1; fi
	@if nm -u $(patsubst %.c,$(BUILD)/%.o,$(INTEGER_SRC)) | \
		grep -qE '^_(sin|cos|tan|asin|acos|atan2?|sinh|cosh|tanh|exp|log(2|10)?|sqrt|cbrt|fabs|floor|ceil|round|pow|fmod|hypot|fmin|fmax)[fl]?$$'; then \
		echo "the core reaches for libm outside the canvas language"; exit 1; fi
	@if grep -nE 'esp_|ESP_|ESP32|UNIHIKER|unihiker' $(CORE_SRC); then \
		echo "the core names a board, and a second board is what this forbids"; \
		echo "everything a board does differently lives behind port/include/knot"; \
		exit 1; fi
	@if grep -nE '\bknot_(log|mem)_[a-z_]+\(' src/loop/loop.c; then \
		echo "the loop reaches past the memory's contract into its records"; \
		echo "a record, an index entry and a band name are the memory's own business:"; \
		echo "loop asks knot/memory.h what to write, fold, seal or recall"; \
		exit 1; fi
	@if grep -rnE 'M5Stack|m5stack|UNIHIKER|unihiker|LilyGO|ESP-BOX|xiaozhi' \
		platform/esp32; then \
		echo "a backend names a board: ESP32 is a chip family, not a product"; \
		echo "what differs between two boards of one family is the board's"; \
		exit 1; fi
	@if grep -rn '#include "bsp/' src include port platform/esp32; then \
		echo "a core file includes a board's BSP header"; \
		echo "a panel driver, an audio codec and an expander are the board's files"; \
		exit 1; fi
	@if grep -rnE '#define[[:space:]]+KNOT_BOARD_[A-Z_]+[[:space:]]+[0-9"]' \
		src include port platform/esp32; then \
		echo "the core defines a board fact: a pin, a partition, a rate"; \
		echo "knot/board_config.h asks the board for it instead"; \
		exit 1; fi
	@if grep -rnE 'M5Stack|m5stack|UNIHIKER|unihiker|LilyGO|ESP-BOX|xiaozhi' \
		seeds/prompt; then \
		echo "a core prompt seed names a board"; \
		echo "the board's own half of env.md is where that sentence lives"; \
		exit 1; fi
	@if [ -d ../boards ] && ! ls ../boards/*/seeds/prompt/env.md >/dev/null 2>&1; then \
		echo "no board project provides seeds/prompt/env.md"; \
		echo "a board says what it is; the core cannot say it for any board"; \
		exit 1; fi
	@echo "l0 health scan passed; the core calls no allocator, no libm, names no"
	@echo "board and answers no board fact"

# The core is linked whole so the scan exercises real modules, not stubs.
$(BUILD)/$(HEALTH_TEST)-test: $(BUILD)/tests/$(HEALTH_TEST)_test.o $(CORE_OBJ)
	$(CC) $(CFLAGS) $^ $(LIBS) -o $@

$(BUILD)/%-test: $(BUILD)/tests/%_test.o $(CORE_OBJ)
	$(CC) $(CFLAGS) $^ $(LIBS) -o $@

# The tools and the Python checks are scripts, and they service a board the same way the
# C does: a defect there costs a person the same hour. Not part of `check`,
# because a host without ruff should still be able to run the C suite.
lint:
	@command -v ruff >/dev/null || { \
		echo "ruff is not on PATH: python3 -m pip install ruff"; exit 1; }
	ruff check . || exit 1
	@echo "lint passed: the Python the tools and the checks are written in"

# The other half of the speech seam: the absent backends a board links when it
# turns the path off. Nothing here runs - what it proves is that a build with the
# option off still compiles and links, which is the whole promise of a module
# that is replaced rather than branched around. The suites stay on the real
# modules: they test what a board with room does.
check-absent:
	$(MAKE) BUILD=$(BUILD)-absent SPEECH=0 $(BUILD)-absent/rows-test
	@KNOT_IO_QUIET=1 ./$(BUILD)-absent/rows-test || exit 1
	$(MAKE) BUILD=$(BUILD)-absent SPEECH=0 all
	@echo "check-absent passed; the absent backends link and the voice row is gone"

clean:
	rm -rf $(BUILD) $(BUILD)-absent
