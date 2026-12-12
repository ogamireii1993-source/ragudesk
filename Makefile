CXX      := g++
CXXFLAGS := -std=c++20 -O3 -Wall -Wextra -pthread -MMD -MP -I.
BUILD    := build
OBJ      := $(BUILD)/obj

CORE_SRCS := \
	core/crypto.cpp \
	core/audio_codec.cpp \
	core/net_socket.cpp \
	core/discovery.cpp \
	core/fec.cpp \
	core/congestion.cpp \
	core/stun.cpp \
	core/relay.cpp \
	core/video_transport.cpp \
	core/session.cpp \
	core/trust_store.cpp \
	core/usbip_tunnel.cpp \
	core/host_engine.cpp

CORE_OBJS := $(patsubst %.cpp,$(OBJ)/%.o,$(CORE_SRCS))

LINUX_HOST_SRCS := \
	platform/linux/x11_virtual_display.cpp \
	platform/linux/x11_capture.cpp \
	platform/linux/x11_input.cpp \
	platform/linux/wayland_portal.cpp \
	platform/linux/wayland_capture.cpp \
	platform/linux/wayland_input.cpp \
	platform/linux/linux_backend.cpp \
	platform/linux/linux_gamepad_host.cpp \
	platform/linux/vulkan_dmabuf.cpp \
	platform/linux/ffmpeg_encoder.cpp \
	platform/linux/pulse_audio.cpp \
	platform/common/opus_codec.cpp

LINUX_HOST_OBJS := $(patsubst %.cpp,$(OBJ)/%.o,$(LINUX_HOST_SRCS))

LINUX_CLIENT_SRCS := \
	platform/linux/vulkan_dmabuf.cpp \
	platform/linux/ffmpeg_decoder.cpp \
	platform/linux/pulse_audio.cpp \
	platform/linux/linux_gamepad_client.cpp \
	platform/linux/sdl3_client.cpp \
	platform/common/opus_codec.cpp

LINUX_CLIENT_OBJS := $(patsubst %.cpp,$(OBJ)/%.o,$(LINUX_CLIENT_SRCS))

HAVE_AVFILTER := $(shell pkg-config --exists libavfilter && echo 1 || echo 0)
FFMPEG_CFLAGS := $(shell pkg-config --cflags libavcodec libavutil libswscale)
FFMPEG_LIBS   := $(shell pkg-config --libs libavcodec libavutil libswscale)
ifeq ($(HAVE_AVFILTER),1)
FFMPEG_CFLAGS += -DRAGUDESK_HAVE_AVFILTER=1 $(shell pkg-config --cflags libavfilter)
FFMPEG_LIBS   += $(shell pkg-config --libs libavfilter)
endif
X11_LIBS      := $(shell pkg-config --libs x11 xext xtst xfixes xrandr)
WAYLAND_CFLAGS := $(shell pkg-config --cflags libpipewire-0.3 gio-2.0 gio-unix-2.0 wayland-client xkbcommon)
WAYLAND_LIBS   := $(shell pkg-config --libs libpipewire-0.3 gio-2.0 gio-unix-2.0 wayland-client xkbcommon)
PULSE_LIBS    := $(shell pkg-config --libs libpulse-simple)
HAVE_OPUS     := $(shell pkg-config --exists opus && echo 1 || echo 0)
ifeq ($(HAVE_OPUS),1)
OPUS_CFLAGS   := -DRAGUDESK_HAVE_OPUS=1 $(shell pkg-config --cflags opus)
OPUS_LIBS     := $(shell pkg-config --libs opus)
else
OPUS_CFLAGS   :=
OPUS_LIBS     :=
endif

HAVE_SDL3 := $(shell pkg-config --exists sdl3 && echo 1 || echo 0)
HAVE_GTK4 := $(shell pkg-config --exists gtk4 && echo 1 || echo 0)

ifeq ($(HAVE_SDL3),1)
SDL3_LIBDIR   := $(shell pkg-config --variable=libdir sdl3)
SDL3_STATIC   := $(shell test -f "$(SDL3_LIBDIR)/libSDL3.a" && ! test -e "$(SDL3_LIBDIR)/libSDL3.so" && echo 1 || echo 0)
SDL3_CFLAGS   := $(shell pkg-config --cflags sdl3)
ifeq ($(SDL3_STATIC),1)
SDL3_LIBS     := $(shell pkg-config --libs --static sdl3)
else
SDL3_LIBS     := $(shell pkg-config --libs sdl3)
endif
endif

ifeq ($(HAVE_GTK4),1)
GTK4_CFLAGS   := $(shell pkg-config --cflags gtk4)
GTK4_LIBS     := $(shell pkg-config --libs gtk4)
endif

ALL_TARGETS := $(BUILD)/ragudesk-host $(BUILD)/ragudesk-relay
ifeq ($(HAVE_SDL3),1)
ALL_TARGETS += $(BUILD)/ragudesk-client
endif
ifeq ($(HAVE_GTK4),1)
ALL_TARGETS += $(BUILD)/ragudesk
endif

.PHONY: all install tests macos check-core-portable clean

all: $(ALL_TARGETS)

check-core-portable:
	$(CXX) -std=c++20 -Wall -Wextra -Werror -O2 -I. -fsyntax-only $(CORE_SRCS)
	@echo "Core portability check passed (zero external dependencies)."

$(OBJ)/core/%.o: core/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJ)/platform/linux/x11_%.o: platform/linux/x11_%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJ)/platform/linux/wayland_%.o: platform/linux/wayland_%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(WAYLAND_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/linux_backend.o: platform/linux/linux_backend.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(WAYLAND_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/linux_gamepad_host.o: platform/linux/linux_gamepad_host.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJ)/platform/linux/linux_gamepad_client.o: platform/linux/linux_gamepad_client.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SDL3_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/ffmpeg_%.o: platform/linux/ffmpeg_%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(FFMPEG_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/vulkan_dmabuf.o: platform/linux/vulkan_dmabuf.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(FFMPEG_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/pulse_audio.o: platform/linux/pulse_audio.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJ)/platform/common/opus_codec.o: platform/common/opus_codec.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(OPUS_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/sdl3_client.o: platform/linux/sdl3_client.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SDL3_CFLAGS) $(FFMPEG_CFLAGS) $(OPUS_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/linux_host_main.o: platform/linux/linux_host_main.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(FFMPEG_CFLAGS) $(OPUS_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/linux_client_main.o: platform/linux/linux_client_main.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SDL3_CFLAGS) $(FFMPEG_CFLAGS) $(OPUS_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/gtk4_app.o: platform/linux/gtk4_app.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(GTK4_CFLAGS) $(FFMPEG_CFLAGS) $(OPUS_CFLAGS) -c $< -o $@

$(OBJ)/platform/windows/win_usbip_dualsense.o: platform/windows/win_usbip_dualsense.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/ragudesk-host: $(CORE_OBJS) $(LINUX_HOST_OBJS) $(OBJ)/platform/linux/linux_host_main.o
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(FFMPEG_LIBS) $(X11_LIBS) $(WAYLAND_LIBS) $(PULSE_LIBS) $(OPUS_LIBS)

$(BUILD)/ragudesk-relay: $(CORE_OBJS) relay/relay_main.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/ragudesk-client: $(CORE_OBJS) $(LINUX_CLIENT_OBJS) $(OBJ)/platform/linux/linux_client_main.o
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(SDL3_LIBS) $(FFMPEG_LIBS) $(PULSE_LIBS) $(OPUS_LIBS)

$(BUILD)/ragudesk: $(CORE_OBJS) $(LINUX_HOST_OBJS) $(OBJ)/platform/linux/gtk4_app.o
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(GTK4_LIBS) $(FFMPEG_LIBS) $(X11_LIBS) $(WAYLAND_LIBS) $(PULSE_LIBS) $(OPUS_LIBS)

$(BUILD)/ragudesk-test-dualsense: tests/test_dualsense_live.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@ $(PULSE_LIBS)

$(BUILD)/test_crypto: $(CORE_OBJS) tests/test_crypto.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/test_transport: $(CORE_OBJS) tests/test_transport.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/test_decode_queue: tests/test_decode_queue.cpp core/decode_queue.hpp core/video_transport.hpp core/protocol.hpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@

$(BUILD)/test_win_pixels: tests/test_win_pixels.cpp platform/windows/win_video_pixels.hpp platform/interfaces.hpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@

$(BUILD)/test_gamepad: $(CORE_OBJS) tests/test_gamepad.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/test_wayland_backend $(BUILD)/test_pipewire_frames: $(BUILD)/%: $(CORE_OBJS) $(LINUX_HOST_OBJS) tests/%.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(WAYLAND_CFLAGS) $^ -o $@ $(FFMPEG_LIBS) $(X11_LIBS) $(WAYLAND_LIBS) $(PULSE_LIBS) $(OPUS_LIBS)

$(BUILD)/test_linux_gamepad: $(CORE_OBJS) $(OBJ)/platform/linux/linux_gamepad_host.o $(OBJ)/platform/linux/linux_gamepad_client.o tests/test_linux_gamepad.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(SDL3_CFLAGS) $^ -o $@ $(SDL3_LIBS) $(PULSE_LIBS)

$(BUILD)/test_loopback_bench: $(CORE_OBJS) $(LINUX_HOST_OBJS) $(OBJ)/platform/linux/ffmpeg_decoder.o tests/test_loopback_bench.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(FFMPEG_CFLAGS) $^ -o $@ $(FFMPEG_LIBS) $(X11_LIBS) $(WAYLAND_LIBS) $(PULSE_LIBS) $(OPUS_LIBS)

$(BUILD)/test_usbip_dualsense: $(CORE_OBJS) $(OBJ)/platform/windows/win_usbip_dualsense.o tests/test_usbip_dualsense.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/test_v2_core: $(CORE_OBJS) tests/test_v2_core.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/test_encoder_cascade $(BUILD)/test_video_motion: $(BUILD)/%: $(CORE_OBJS) $(OBJ)/platform/linux/vulkan_dmabuf.o $(OBJ)/platform/linux/ffmpeg_encoder.o $(OBJ)/platform/linux/ffmpeg_decoder.o tests/%.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(FFMPEG_CFLAGS) $^ -o $@ $(FFMPEG_LIBS)

$(BUILD)/test_v2_audio: $(CORE_OBJS) $(OBJ)/platform/common/opus_codec.o tests/test_v2_audio.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(OPUS_CFLAGS) $^ -o $@ $(OPUS_LIBS)

$(BUILD)/test_v2_relay: $(CORE_OBJS) tests/test_v2_relay.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

TEST_NAMES := test_crypto test_transport test_decode_queue test_win_pixels \
              test_v2_core test_v2_audio test_v2_relay test_gamepad test_usbip_dualsense \
              test_encoder_cascade test_video_motion test_wayland_backend test_pipewire_frames
ifeq ($(HAVE_SDL3),1)
TEST_NAMES += test_linux_gamepad
endif
TEST_BINS := $(addprefix $(BUILD)/,$(TEST_NAMES) test_loopback_bench)

tests: check-core-portable $(TEST_BINS)
	@set -e; for test in $(TEST_BINS); do echo "./$$test"; "./$$test"; done

PREFIX ?= $(HOME)/.local

install: all
	install -d "$(PREFIX)/bin" "$(PREFIX)/share/ragudesk/devices" \
		"$(PREFIX)/share/icons/hicolor/256x256/apps" \
		"$(PREFIX)/share/icons/hicolor/scalable/apps" \
		"$(PREFIX)/share/applications"
	@if [ -f "$(BUILD)/ragudesk" ]; then install -m 0755 "$(BUILD)/ragudesk" "$(PREFIX)/bin/ragudesk"; fi
	install -m 0755 "$(BUILD)/ragudesk-host" "$(PREFIX)/bin/ragudesk-host"
	install -m 0755 "$(BUILD)/ragudesk-relay" "$(PREFIX)/bin/ragudesk-relay"
	@if [ -f "$(BUILD)/ragudesk-client" ]; then install -m 0755 "$(BUILD)/ragudesk-client" "$(PREFIX)/bin/ragudesk-client"; fi
	install -m 0644 assets/devices/*.png "$(PREFIX)/share/ragudesk/devices/"
	install -m 0755 scripts/setup_wayland_uinput.sh "$(PREFIX)/share/ragudesk/setup_wayland_uinput.sh"
	install -m 0644 assets/ragudesk-icon.png "$(PREFIX)/share/icons/hicolor/256x256/apps/ragudesk.png"
	install -m 0644 assets/ragudesk-icon.svg "$(PREFIX)/share/icons/hicolor/scalable/apps/ragudesk.svg"
	printf '[Desktop Entry]\nType=Application\nName=RaguDesk 2.0\nComment=Ultra-Low Latency Native Remote Desktop\nExec=%s/bin/ragudesk\nIcon=ragudesk\nTerminal=false\nCategories=Network;RemoteAccess;\nStartupWMClass=com.ragudesk.app\n' "$(PREFIX)" > "$(PREFIX)/share/applications/ragudesk.desktop"

macos:
	bash scripts/build_macos.sh

clean:
	rm -rf $(BUILD)

-include $(wildcard $(OBJ)/*/*.d $(OBJ)/*/*/*.d)
