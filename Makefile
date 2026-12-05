CC      := clang
CFLAGS  := -O2 -Wall -Wextra -Werror -std=c11 -arch arm64 -fstack-protector-strong -D_FORTIFY_SOURCE=2
LDFLAGS := -framework IOKit -framework CoreFoundation -lIOReport

BIN_DIR     := bin
DIST_DIR    := dist
LAUNCHER    := $(BIN_DIR)/m1ctl
BIN_ENT     := $(BIN_DIR)/m1ctl-ent
BIN_ROOT    := $(BIN_DIR)/m1ctl-root
SRCS        := src/m1ctl.c src/m1ctl_tui.c
DISPATCH_SRC:= src/m1ctl_dispatch.c
HDRS        := src/m1ctl.h
ENTITLEMENTS:= src/entitlements.plist
PREFIX      ?= /usr/local
VERSION     := $(shell awk -F'"' '/M1CTL_VERSION/{print $$2; exit}' src/m1ctl.h)

.PHONY: all clean install dist

all: $(LAUNCHER) $(BIN_ENT) $(BIN_ROOT)

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

$(BIN_ENT): $(SRCS) $(HDRS) $(ENTITLEMENTS) | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)
	codesign -s - --entitlements $(ENTITLEMENTS) --force $@

$(BIN_ROOT): $(SRCS) $(HDRS) | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)
	codesign -s - --force $@

$(LAUNCHER): $(DISPATCH_SRC) | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $(DISPATCH_SRC)
	codesign -s - --force $@

install: all
	mkdir -p $(PREFIX)/bin $(PREFIX)/libexec/m1ctl
	install -m 0755 $(BIN_ENT) $(PREFIX)/libexec/m1ctl/m1ctl-ent
	install -m 0755 $(BIN_ROOT) $(PREFIX)/libexec/m1ctl/m1ctl-root
	install -m 0755 $(LAUNCHER) $(PREFIX)/bin/m1ctl
	codesign -s - --entitlements $(ENTITLEMENTS) --force $(PREFIX)/libexec/m1ctl/m1ctl-ent
	codesign -s - --force $(PREFIX)/libexec/m1ctl/m1ctl-root
	codesign -s - --force $(PREFIX)/bin/m1ctl

dist: all
	mkdir -p $(DIST_DIR)
	tar -czf $(DIST_DIR)/m1ctl-$(VERSION)-arm64-apple-darwin.tar.gz \
		-C $(BIN_DIR) m1ctl m1ctl-ent m1ctl-root
	shasum -a 256 $(DIST_DIR)/m1ctl-$(VERSION)-arm64-apple-darwin.tar.gz \
		> $(DIST_DIR)/m1ctl-$(VERSION)-arm64-apple-darwin.tar.gz.sha256
	@cat $(DIST_DIR)/m1ctl-$(VERSION)-arm64-apple-darwin.tar.gz.sha256

clean:
	rm -rf $(BIN_DIR) $(DIST_DIR)
