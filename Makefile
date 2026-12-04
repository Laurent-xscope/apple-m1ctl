CC      := clang
CFLAGS  := -O2 -Wall -Wextra -Werror -std=c11 -arch arm64
LDFLAGS := -framework IOKit -framework CoreFoundation -lIOReport

TARGET      := bin/m1ctl
TARGET_ENT  := bin/m1ctl-ent
TARGET_ROOT := bin/m1ctl-root
SRCS        := src/m1ctl.c src/m1ctl_tui.c
HDRS        := src/m1ctl.h
DISP_SRC    := src/m1ctl_dispatch.c
ENT         := src/entitlements.plist
PREFIX      ?= $(shell [ -d /opt/homebrew/bin ] && echo /opt/homebrew/bin || echo /usr/local/bin)
VERSION     := $(shell sed -n 's/.*M1CTL_VERSION[[:space:]]*"\([^"]*\)".*/\1/p' src/m1ctl.h)

.PHONY: all install uninstall dist clean

all: $(TARGET) $(TARGET_ENT) $(TARGET_ROOT)

$(TARGET_ENT): $(SRCS) $(HDRS) $(ENT)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o $(TARGET_ENT)
	codesign --force --sign - --entitlements $(ENT) $(TARGET_ENT)

$(TARGET_ROOT): $(SRCS) $(HDRS)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o $(TARGET_ROOT)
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

dist: all
	@mkdir -p dist/m1ctl-$(VERSION)-darwin-arm64
	cp $(TARGET) $(TARGET_ENT) $(TARGET_ROOT) $(ENT) LICENSE README.md dist/m1ctl-$(VERSION)-darwin-arm64/
	tar -czf dist/m1ctl-darwin-arm64.tar.gz -C dist/m1ctl-$(VERSION)-darwin-arm64 .
	shasum -a 256 dist/m1ctl-darwin-arm64.tar.gz | tee dist/m1ctl-darwin-arm64.tar.gz.sha256

clean:
	rm -rf $(TARGET) $(TARGET_ENT) $(TARGET_ROOT) dist
