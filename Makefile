# xivime: build, test and install.
#
#   make            the IME module and the daemon, into build/
#   make tools      also the test host and the diagnostic IME
#   make check      the self-test; needs XIVIME_PREFIX=<scratch Wine prefix>
#   make install    into $(DESTDIR)$(PREFIX)
#
# zig is used only as a C compiler that can target Windows (pacman -S zig).

PREFIX ?= /usr/local
BUILD ?= build
CC ?= cc
CFLAGS ?= -O2
PKG_CONFIG ?= pkg-config
ZIG ?= $(if $(shell command -v zig 2>/dev/null),zig,$(CURDIR)/.toolchain/zig.sh)

# The host's CFLAGS are meant for ELF binaries; the Windows side gets its own.
WIN_CC = $(ZIG) cc -target x86_64-windows-gnu
WIN_CFLAGS = -O2 -s -Wall -Wno-unused-parameter -municode
WARNINGS = -Wall -Wextra -Wno-unused-parameter

ime_sources = ime/xivime.c ime/link.c ime/keymap.c
ime_headers = ime/xivime.h ime/immdev_min.h common/proto.h

.PHONY: all tools check install clean
all: $(BUILD)/xivime.ime $(BUILD)/xivimed
tools: all $(BUILD)/imehost.exe $(BUILD)/probe/xivime.ime

$(BUILD)/xivime.ime: $(ime_sources) ime/xivime.def $(ime_headers)
	@mkdir -p $(@D)
	$(WIN_CC) $(WIN_CFLAGS) -shared -o $@ $(ime_sources) ime/xivime.def -limm32 -luser32 -lws2_32

$(BUILD)/xivimed: daemon/xivimed.c common/proto.h
	@mkdir -p $(@D)
	$(CC) $(WARNINGS) $(CFLAGS) $(shell $(PKG_CONFIG) --cflags libsystemd) -o $@ daemon/xivimed.c \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs libsystemd)

# Stand-in for the game, used by the self-test.
$(BUILD)/imehost.exe: host/imehost.c
	@mkdir -p $(@D)
	$(WIN_CC) $(WIN_CFLAGS) -o $@ host/imehost.c -limm32 -luser32 -lole32

# An IME with a fixed answer that logs how an application calls it (see probe/probe.c).
$(BUILD)/probe/xivime.ime: probe/probe.c probe/probe.def ime/immdev_min.h
	@mkdir -p $(@D)
	$(WIN_CC) $(WIN_CFLAGS) -Iime -shared -o $@ probe/probe.c probe/probe.def -limm32 -luser32

check: tools
	@[ -n "$(XIVIME_PREFIX)" ] || { echo "set XIVIME_PREFIX to a scratch Wine prefix (not the game's)" >&2; exit 1; }
	XIVIME_PREFIX="$(XIVIME_PREFIX)" XIVIME_BUILD="$(abspath $(BUILD))" scripts/selftest.sh

install: all
	install -Dm755 $(BUILD)/xivimed $(DESTDIR)$(PREFIX)/bin/xivimed
	install -Dm755 scripts/xivime $(DESTDIR)$(PREFIX)/bin/xivime
	install -Dm644 $(BUILD)/xivime.ime $(DESTDIR)$(PREFIX)/lib/xivime/xivime.ime
	install -d $(DESTDIR)$(PREFIX)/lib/systemd/user
	sed 's|@BINDIR@|$(PREFIX)/bin|' systemd/xivimed.service.in > $(DESTDIR)$(PREFIX)/lib/systemd/user/xivimed.service
	install -Dm644 README.md $(DESTDIR)$(PREFIX)/share/doc/xivime/README.md
	install -Dm644 DESIGN.md $(DESTDIR)$(PREFIX)/share/doc/xivime/DESIGN.md
	install -Dm644 LICENSE $(DESTDIR)$(PREFIX)/share/licenses/xivime/LICENSE

clean:
	rm -rf build
