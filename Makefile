CC      ?= gcc
CFLAGS  ?= -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Wno-unused-parameter -O2 -g
CPPFLAGS += -Iinclude -Isrc -I/usr/include/libdwarf
LDFLAGS += -ldwarf -lelf -lopcodes -lbfd -lz -lreadline

TARGET  := veridoc
SRCDIR  := src
BUILDDIR := build

SOURCES := $(wildcard $(SRCDIR)/*.c)
OBJECTS := $(patsubst $(SRCDIR)/%.c,$(BUILDDIR)/%.o,$(SOURCES))
DEPS    := $(OBJECTS:.o=.d)

.PHONY: all clean test install

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(BUILDDIR)/%.o: $(SRCDIR)/%.c | $(BUILDDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BUILDDIR):
	mkdir -p $@

-include $(DEPS)

# 示例程序
examples/demo: examples/demo.c
	$(CC) -g -O0 -o $@ $<

test: $(TARGET) examples/demo
	python3 -m pytest -q tests 2>/dev/null || ./tests/run_tests.sh

install: $(TARGET)
	install -d $(DESTDIR)/usr/local/bin
	install -m 755 $(TARGET) $(DESTDIR)/usr/local/bin/

clean:
	rm -rf $(BUILDDIR) $(TARGET) examples/demo

.PHONY: all clean test install
