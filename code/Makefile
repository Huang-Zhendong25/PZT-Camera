CC ?= cc
CPPFLAGS += -D_GNU_SOURCE
HEADERS := .deps/sysroot/usr/include
ifneq ($(wildcard $(HEADERS)),)
CPPFLAGS += -isystem $(HEADERS) -isystem $(HEADERS)/$(shell $(CC) -dumpmachine)
endif
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -Wformat=2 -Wshadow -Wstrict-prototypes
LDLIBS += -l:libcurl.so.4 -l:libjson-c.so.5 -l:libcrypto.so.3 -ljpeg -lavformat -lavcodec -lavutil -lswscale -lX11 -pthread
# 优先使用工程解包的开发头，与板端已装 MPP/GStreamer 运行库配合。
WITH_MPP ?= 1
ifeq ($(WITH_MPP),1)
CPPFLAGS += -DIPC_GSTREAMER
ifneq ($(wildcard $(HEADERS)/gstreamer-1.0/gst/gst.h),)
CPPFLAGS += -isystem $(HEADERS)/gstreamer-1.0 -isystem $(HEADERS)/glib-2.0 -isystem .deps/sysroot/usr/lib/$(shell $(CC) -dumpmachine)/glib-2.0/include
LDLIBS += -l:libgstapp-1.0.so.0 -l:libgstvideo-1.0.so.0 -l:libgstreamer-1.0.so.0 -l:libgobject-2.0.so.0 -l:libglib-2.0.so.0
else
CPPFLAGS += $(shell pkg-config --cflags gstreamer-app-1.0 gstreamer-video-1.0)
LDLIBS += $(shell pkg-config --libs gstreamer-app-1.0 gstreamer-video-1.0)
endif
HW_SRC := mpp_preview.c
endif
SRC := main.c camera.c photo.c auth.c ptz.c settings.c video.c gimbal.c gimbal_keys.c gimbal_window.c $(HW_SRC)
HDR := camera.h auth.h ptz.h settings.h image_fields.h video.h gimbal.h gimbal_keys.h mpp_preview.h
OBJ := $(SRC:.c=.o) device.o

.PHONY: all clean test test-video
all: ipc
ipc: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

%.o: %.c $(HDR) Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

test: $(SRC) $(HDR) ../test_code/loopback.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -DGIMBAL_PTY_ONLY -I. $(LDFLAGS) -o ../test_code/ipc_test $(SRC) ../test_code/loopback.c $(LDLIBS)
	python3 -m unittest discover -v -s ../test_code -p "test_*.py"

test-video:
	python3 ../test_code/rtsp_auth_test.py
	bash ../test_code/test_video.sh

clean:
	$(RM) ipc $(OBJ) ../test_code/ipc_test

.PHONY: gui studio
studio: ipc gui
gui:
	cmake -S gui -B .gui-build -DCMAKE_BUILD_TYPE=Release
	cmake --build .gui-build --parallel 3

.PHONY: test-ui test-preview-hw test-ui-video
test-ui:
	cmake -S gui -B ../test_code/.build-ui -DCMAKE_BUILD_TYPE=Release -DBUILD_GUI_TESTS=ON
	cmake --build ../test_code/.build-ui --target studio_test --parallel 3
	timeout 45s ../test_code/.build-ui/studio_test
	timeout 22s ../test_code/.build-ui/studio_test --focus-scene
	timeout 30s ../test_code/.build-ui/studio_test --af-motion

test-preview-hw:
	python3 ../test_code/preview_hw.py

test-ui-video: test-ui
	python3 ../test_code/station_video.py
