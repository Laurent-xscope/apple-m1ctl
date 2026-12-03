CC      := clang
CFLAGS  := -O2 -Wall -Wextra -Werror -std=c11 -arch arm64
LDFLAGS := -framework IOKit -framework CoreFoundation -lIOReport

TARGET      := bin/m1ctl
TARGET_ENT  := bin/m1ctl-ent
TARGET_ROOT := bin/m1ctl-root
SRC         := src/m1ctl.c
DISP_SRC    := src/m1ctl_dispatch.c
ENT         := src/entitlements.plist
PREFIX      ?= $(shell [ -d /opt/homebrew/bin ] && echo /opt/homebrew/bin || echo /usr/local/bin)

.PHONY: all install uninstall clean

all: $(TARGET) $(TARGET_ENT) $(TARGET_ROOT)

$(TARGET_ENT): $(SRC) $(ENT)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRC) $(LDFLAGS) -o $(TARGET_ENT)
	codesign --force --sign - --entitlements $(ENT) $(TARGET_ENT)

$(TARGET_ROOT): $(SRC)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRC) $(LDFLAGS) -o $(TARGET_ROOT)
	codesign --force --sign - $(TARGET_ROOT)

$(TARGET): $(DISP_SRC)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(DISP_SRC) -o $(TARGET)
	codesign --force --sign - $(TARGET)

install: all
	@mkdir -p $(PREFIX)
	ln -sf $(abspath $(TARGET)) $(PREFIX)/m1ctl

uninstall:
	rm -f $(PREFIX)/m1ctl

clean:
	rm -f $(TARGET) $(TARGET_ENT) $(TARGET_ROOT)
