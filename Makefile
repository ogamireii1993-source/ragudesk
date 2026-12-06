CXX      := g++
CXXFLAGS := -std=c++20 -O3 -Wall -Wextra -pthread -MMD -MP -I.
BUILD    := build
OBJ      := $(BUILD)/obj

CORE_SRCS := \
	core/crypto.cpp \
	core/audio_codec.cpp \
	core/net_socket.cpp \
	core/discovery.cpp \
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
	platform/linux/ffmpeg_encoder.cpp \
	platform/linux/pulse_audio.cpp

LINUX_HOST_OBJS := $(patsubst %.cpp,$(OBJ)/%.o,$(LINUX_HOST_SRCS))

LINUX_CLIENT_SRCS := \
	platform/linux/ffmpeg_decoder.cpp \
	platform/linux/pulse_audio.cpp \
	platform/linux/linux_gamepad_client.cpp \
	platform/linux/sdl3_client.cpp

LINUX_CLIENT_OBJS := $(patsubst %.cpp,$(OBJ)/%.o,$(LINUX_CLIENT_SRCS))

FFMPEG_CFLAGS := $(shell pkg-config --cflags libavcodec libavutil libswscale)
FFMPEG_LIBS   := $(shell pkg-config --libs libavcodec libavutil libswscale)
X11_LIBS      := $(shell pkg-config --libs x11 xext xtst xfixes xrandr)
WAYLAND_CFLAGS := $(shell pkg-config --cflags libpipewire-0.3 gio-2.0 gio-unix-2.0 wayland-client xkbcommon)
WAYLAND_LIBS   := $(shell pkg-config --libs libpipewire-0.3 gio-2.0 gio-unix-2.0 wayland-client xkbcommon)
PULSE_LIBS    := $(shell pkg-config --libs libpulse-simple)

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

ALL_TARGETS := $(BUILD)/ragudesk-host
ifeq ($(HAVE_SDL3),1)
ALL_TARGETS += $(BUILD)/ragudesk-client
endif
ifeq ($(HAVE_GTK4),1)
ALL_TARGETS += $(BUILD)/ragudesk
endif

.PHONY: all tests macos check-core-portable clean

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

$(OBJ)/platform/linux/pulse_audio.o: platform/linux/pulse_audio.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJ)/platform/linux/sdl3_client.o: platform/linux/sdl3_client.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SDL3_CFLAGS) $(FFMPEG_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/linux_host_main.o: platform/linux/linux_host_main.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(FFMPEG_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/linux_client_main.o: platform/linux/linux_client_main.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SDL3_CFLAGS) $(FFMPEG_CFLAGS) -c $< -o $@

$(OBJ)/platform/linux/gtk4_app.o: platform/linux/gtk4_app.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(GTK4_CFLAGS) $(FFMPEG_CFLAGS) -c $< -o $@

$(OBJ)/platform/windows/win_usbip_dualsense.o: platform/windows/win_usbip_dualsense.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/ragudesk-host: $(CORE_OBJS) $(LINUX_HOST_OBJS) $(OBJ)/platform/linux/linux_host_main.o
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(FFMPEG_LIBS) $(X11_LIBS) $(WAYLAND_LIBS) $(PULSE_LIBS)

$(BUILD)/ragudesk-client: $(CORE_OBJS) $(LINUX_CLIENT_OBJS) $(OBJ)/platform/linux/linux_client_main.o
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(SDL3_LIBS) $(FFMPEG_LIBS) $(PULSE_LIBS)

$(BUILD)/ragudesk: $(CORE_OBJS) $(LINUX_HOST_OBJS) $(OBJ)/platform/linux/gtk4_app.o
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(GTK4_LIBS) $(FFMPEG_LIBS) $(X11_LIBS) $(WAYLAND_LIBS) $(PULSE_LIBS)

$(BUILD)/ragudesk-test-dualsense: tests/test_dualsense_live.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $< -o $@ $(PULSE_LIBS)

$(BUILD)/test_crypto: $(CORE_OBJS) tests/test_crypto.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/test_transport: $(CORE_OBJS) tests/test_transport.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/test_gamepad: $(CORE_OBJS) tests/test_gamepad.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/test_wayland_backend: $(CORE_OBJS) $(LINUX_HOST_OBJS) tests/test_wayland_backend.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(WAYLAND_CFLAGS) $^ -o $@ $(FFMPEG_LIBS) $(X11_LIBS) $(WAYLAND_LIBS) $(PULSE_LIBS)

$(BUILD)/test_linux_gamepad: $(CORE_OBJS) $(OBJ)/platform/linux/linux_gamepad_host.o $(OBJ)/platform/linux/linux_gamepad_client.o tests/test_linux_gamepad.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(SDL3_CFLAGS) $^ -o $@ $(SDL3_LIBS) $(PULSE_LIBS)

$(BUILD)/test_loopback_bench: $(CORE_OBJS) $(LINUX_HOST_OBJS) $(OBJ)/platform/linux/ffmpeg_decoder.o tests/test_loopback_bench.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(FFMPEG_CFLAGS) $^ -o $@ $(FFMPEG_LIBS) $(X11_LIBS) $(WAYLAND_LIBS) $(PULSE_LIBS)

$(BUILD)/test_usbip_dualsense: $(CORE_OBJS) $(OBJ)/platform/windows/win_usbip_dualsense.o tests/test_usbip_dualsense.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/test_encoder_cascade: $(CORE_OBJS) $(OBJ)/platform/linux/ffmpeg_encoder.o $(OBJ)/platform/linux/ffmpeg_decoder.o tests/test_encoder_cascade.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(FFMPEG_CFLAGS) $^ -o $@ $(FFMPEG_LIBS)

TEST_BINS := $(BUILD)/test_crypto $(BUILD)/test_transport $(BUILD)/test_gamepad $(BUILD)/test_usbip_dualsense $(BUILD)/test_encoder_cascade $(BUILD)/test_wayland_backend $(BUILD)/test_loopback_bench
ifeq ($(HAVE_SDL3),1)
TEST_BINS += $(BUILD)/test_linux_gamepad
endif

tests: check-core-portable $(TEST_BINS)
	./$(BUILD)/test_crypto
	./$(BUILD)/test_transport
	./$(BUILD)/test_gamepad
	./$(BUILD)/test_usbip_dualsense
	./$(BUILD)/test_encoder_cascade
	./$(BUILD)/test_wayland_backend
ifeq ($(HAVE_SDL3),1)
	./$(BUILD)/test_linux_gamepad
endif
	./$(BUILD)/test_loopback_bench

macos:
	bash scripts/build_macos.sh

clean:
	rm -rf $(BUILD)

-include $(wildcard $(OBJ)/*/*.d $(OBJ)/*/*/*.d)
