# ASCII Video Studio - Makefile
#
# C core (src/) + SwiftUI app (app/). Swift calls the C functions directly
# through app/Bridging.h.

APP       := ascii-video-studio
CC        := clang
SWIFTC    := swiftc
BUILD     := build
MACOS_MIN := 27.0

PKGS      := libavformat libavcodec libavutil libswscale libswresample libavdevice
FRAMEWORKS := -framework CoreText -framework CoreGraphics -framework CoreFoundation -framework ImageIO

CFLAGS    := -std=c11 -Wall -Wextra -Wpedantic -g -O2 -mmacosx-version-min=$(MACOS_MIN) \
             -Isrc $(shell pkg-config --cflags $(PKGS))
LDFLAGS   := $(shell pkg-config --libs $(PKGS)) $(FRAMEWORKS) -lm -lpthread

SWIFTFLAGS := -O -g -swift-version 5 -parse-as-library \
              -target arm64-apple-macos$(MACOS_MIN) \
              -import-objc-header app/Bridging.h -Isrc

CORE      := $(patsubst %.c,$(BUILD)/%.o,$(wildcard src/*.c))
ENGINE    := $(BUILD)/src/ascii.o
VIDEO     := $(BUILD)/src/video.o
RENDER    := $(BUILD)/src/render.o
EXPORT    := $(BUILD)/src/export.o
SWIFT_SRC := $(wildcard app/*.swift)

TESTS     := test_ascii test_video test_render test_export

.PHONY: all run test tools samples app dmg clean

all: $(BUILD)/$(APP)

# The app: all Swift files compiled together, linked with the C core.
$(BUILD)/$(APP): $(SWIFT_SRC) app/Bridging.h $(wildcard src/*.h) $(CORE)
	$(SWIFTC) $(SWIFTFLAGS) $(SWIFT_SRC) $(CORE) $(LDFLAGS) -o $@

run: app
	open "$(BUILD)/ASCII Video Studio.app"

# Command-line tools
tools: $(BUILD)/vid2ascii

$(BUILD)/vid2ascii: $(BUILD)/tools/vid2ascii.o $(ENGINE) $(VIDEO)
	$(CC) $^ -o $@ $(LDFLAGS)

$(BUILD)/make_icon: $(BUILD)/tools/make_icon.o $(ENGINE) $(RENDER)
	$(CC) $^ -o $@ $(LDFLAGS)

# Unit tests (C core). Video/export tests need `make samples`.
test: $(addprefix $(BUILD)/,$(TESTS))
	@for t in $(TESTS); do ./$(BUILD)/$$t || exit 1; done

$(BUILD)/test_ascii: $(BUILD)/tests/test_ascii.o $(ENGINE)
	$(CC) $^ -o $@ -lm

$(BUILD)/test_video: $(BUILD)/tests/test_video.o $(VIDEO)
	$(CC) $^ -o $@ $(LDFLAGS)

$(BUILD)/test_render: $(BUILD)/tests/test_render.o $(ENGINE) $(VIDEO) $(RENDER)
	$(CC) $^ -o $@ $(LDFLAGS)

$(BUILD)/test_export: $(BUILD)/tests/test_export.o $(ENGINE) $(VIDEO) $(RENDER) $(EXPORT)
	$(CC) $^ -o $@ $(LDFLAGS)

samples:
	sh tools/make_samples.sh

# macOS application bundle and disk image
app: all $(BUILD)/make_icon
	bash tools/package_app.sh

dmg: app
	bash tools/make_dmg.sh

$(BUILD)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

clean:
	rm -rf $(BUILD)/*

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
