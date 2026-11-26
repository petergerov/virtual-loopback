# Virtual Loopback — a virtual audio cable for macOS
#
#   make                 build build/VirtualLoopback.driver (universal, ad-hoc signed)
#   make test            run the unit tests and the simulated-HAL driver tests (no install needed)
#   sudo make install    install into /Library/Audio/Plug-Ins/HAL and restart Core Audio
#   make livetest        after installing: loop a test signal through every device via the real HAL
#   make mutation-test   check that the tests catch deliberately broken drivers
#   sudo make uninstall  remove the driver and restart Core Audio
#   make pkg             build an installer .pkg and .dmg in build/
#
# Signing: SIGN_ID="-" (default) signs ad-hoc. For distribution pass a Developer ID, e.g.
#   make pkg SIGN_ID="Developer ID Application: Your Name (TEAMID)"
# See docs/releasing.md.

NAME       := VirtualLoopback
VERSION    := 1.0.0
BUNDLE_ID  ?= io.github.virtual-loopback.driver
SIGN_ID    ?= -

BUILD      := build
DRIVER     := $(BUILD)/$(NAME).driver
BINARY     := $(DRIVER)/Contents/MacOS/$(NAME)

DRIVER_SRC := $(wildcard driver/src/*.c)
DRIVER_HDR := $(wildcard driver/src/*.h)

ARCHS      := -arch arm64 -arch x86_64
MINOS      := -mmacosx-version-min=11.0
CFLAGS     := -std=c11 -O2 -g -Wall -Wextra -Wno-unused-parameter -fvisibility=hidden $(MINOS) \
              -DVLB_BUNDLE_ID='"$(BUNDLE_ID)"'
FRAMEWORKS := -framework CoreAudio -framework CoreFoundation

ifeq ($(SIGN_ID),-)
  SIGN_FLAGS := --force --sign -
else
  SIGN_FLAGS := --force --sign "$(SIGN_ID)" --options runtime --timestamp
endif

.PHONY: all test livetest mutation-test install uninstall pkg clean

all: $(BUILD)/.driver.stamp

# ---- driver bundle -----------------------------------------------------------------------

# Linked outside the bundle so the .dSYM (kept for crash symbolication) is not shipped in it.
$(BUILD)/obj/$(NAME): $(DRIVER_SRC) $(DRIVER_HDR) Makefile
	@mkdir -p $(dir $@)
	clang $(ARCHS) $(CFLAGS) -bundle $(FRAMEWORKS) -o $@ $(DRIVER_SRC)

$(BINARY): $(BUILD)/obj/$(NAME)
	@mkdir -p $(dir $@)
	cp $< $@

$(DRIVER)/Contents/Info.plist: driver/Info.plist.in Makefile
	@mkdir -p $(dir $@)
	sed -e 's/@BUNDLE_ID@/$(BUNDLE_ID)/g' -e 's/@VERSION@/$(VERSION)/g' $< > $@
	plutil -lint -s $@

$(BUILD)/.driver.stamp: $(BINARY) $(DRIVER)/Contents/Info.plist
	codesign $(SIGN_FLAGS) $(DRIVER)
	@touch $@

# ---- tests & tools -----------------------------------------------------------------------

$(BUILD)/test_loopback_buffer: tests/test_loopback_buffer.c tests/check.h driver/src/loopback_buffer.c driver/src/loopback_buffer.h
	@mkdir -p $(BUILD)
	clang $(CFLAGS) -o $@ tests/test_loopback_buffer.c driver/src/loopback_buffer.c

$(BUILD)/test_driver: tests/test_driver.c tests/hal_harness.c tests/hal_harness.h tests/check.h
	@mkdir -p $(BUILD)
	clang $(CFLAGS) $(FRAMEWORKS) -o $@ tests/test_driver.c tests/hal_harness.c

$(BUILD)/vlb-livetest: tools/vlb-livetest.c
	@mkdir -p $(BUILD)
	clang $(ARCHS) $(CFLAGS) $(FRAMEWORKS) -o $@ $<

test: all $(BUILD)/test_loopback_buffer $(BUILD)/test_driver
	@echo "== unit tests: loopback buffer"
	@$(BUILD)/test_loopback_buffer
	@echo "== driver tests: simulated HAL"
	@$(BUILD)/test_driver $(DRIVER)

livetest: $(BUILD)/vlb-livetest
	$(BUILD)/vlb-livetest

mutation-test: all $(BUILD)/test_driver
	python3 tests/mutation_test.py

# ---- install & package -------------------------------------------------------------------

install: all
	scripts/install.sh $(DRIVER)

uninstall:
	scripts/uninstall.sh

pkg: all
	VERSION=$(VERSION) BUNDLE_ID=$(BUNDLE_ID) scripts/make-pkg.sh $(DRIVER)

clean:
	rm -rf $(BUILD)
