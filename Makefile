CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O2
WING_CFLAGS := $(shell pkg-config --cflags WINGs 2>/dev/null)
WING_LIBS   := $(shell pkg-config --libs WINGs 2>/dev/null)

TARGET := wmfilebrowser
SRCS   := src/main.c src/fs_ops.c src/history.c src/places.c src/file_view.c src/context_menu.c
HDRS   := src/fs_ops.h src/history.h src/places.h src/file_view.h src/context_menu.h
OBJS   := $(SRCS:.c=.o)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(WING_LIBS) -lX11

src/%.o: src/%.c $(HDRS)
	$(CC) $(CFLAGS) $(WING_CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET)

.PHONY: all clean
