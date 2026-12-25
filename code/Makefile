CC ?= cc
CPPFLAGS += -D_GNU_SOURCE
HEADERS := .deps/sysroot/usr/include
ifneq ($(wildcard $(HEADERS)),)
CPPFLAGS += -isystem $(HEADERS) -isystem $(HEADERS)/$(shell $(CC) -dumpmachine)
endif
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -Wformat=2 -Wshadow -Wstrict-prototypes
LDLIBS += -l:libcurl.so.4 -l:libjson-c.so.5 -l:libcrypto.so.3 -ljpeg -lavformat -lavcodec -lavutil -lswscale -lX11 -pthread
SRC := main.c camera.c photo.c auth.c ptz.c settings.c video.c gimbal.c gimbal_keys.c gimbal_window.c
HDR := camera.h auth.h ptz.h settings.h video.h gimbal.h gimbal_keys.h
OBJ := $(SRC:.c=.o) device.o

.PHONY: all clean test test-video
all: ipc
ipc: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

%.o: %.c $(HDR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

test: $(SRC) $(HDR) ../test_code/loopback.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -DGIMBAL_PTY_ONLY -I. $(LDFLAGS) -o ../test_code/ipc_test $(SRC) ../test_code/loopback.c $(LDLIBS)
	python3 -m unittest discover -v -s ../test_code -p "test_*.py"

test-video:
	python3 ../test_code/rtsp_auth_test.py
	bash ../test_code/test_video.sh

clean:
	$(RM) ipc $(OBJ) ../test_code/ipc_test
