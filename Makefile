CXX      ?= g++
CC       ?= cc
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra
PKGS     := glfw3 glew zlib wayland-client wayland-egl egl
CXXFLAGS += $(shell pkg-config --cflags $(PKGS))
LDLIBS   := $(shell pkg-config --libs $(PKGS)) -lGL

SCANNER  := wayland-scanner
PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
GEN      := gen

# Vendored + system protocol XML -> wayland-scanner client headers and glue code.
# xdg-shell glue is linked because wlr-layer-shell's message table references xdg_popup_interface
# (via get_popup), even though the wallpaper never creates a popup.
GEN_HDRS := $(GEN)/wlr-layer-shell-unstable-v1-client-protocol.h \
            $(GEN)/xdg-output-unstable-v1-client-protocol.h \
            $(GEN)/xdg-shell-client-protocol.h
GEN_SRCS := $(GEN)/wlr-layer-shell-unstable-v1-protocol.c \
            $(GEN)/xdg-output-unstable-v1-protocol.c \
            $(GEN)/xdg-shell-protocol.c
GEN_OBJS := $(GEN_SRCS:.c=.o)

HDRS := src/scene.hpp src/shaders.hpp src/qrc.hpp src/rsxfp.hpp src/rsxvp.hpp src/particles.hpp src/cloth.hpp src/wallpaper.hpp src/layout.hpp src/config.hpp

ps3waves: src/main.o src/wallpaper.o $(GEN_OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDLIBS)

src/main.o: src/main.cpp $(HDRS) $(GEN_HDRS)
	$(CXX) $(CXXFLAGS) -I$(GEN) -c -o $@ src/main.cpp

src/wallpaper.o: src/wallpaper.cpp $(HDRS) $(GEN_HDRS)
	$(CXX) $(CXXFLAGS) -I$(GEN) -c -o $@ src/wallpaper.cpp

$(GEN)/%-protocol.o: $(GEN)/%-protocol.c
	$(CC) -O2 -c -o $@ $<

# wlr-layer-shell XML is vendored (not shipped by wayland-protocols); xdg-output is a system file.
$(GEN)/wlr-layer-shell-unstable-v1-client-protocol.h: protocol/wlr-layer-shell-unstable-v1.xml | $(GEN)
	$(SCANNER) client-header $< $@
$(GEN)/wlr-layer-shell-unstable-v1-protocol.c: protocol/wlr-layer-shell-unstable-v1.xml | $(GEN)
	$(SCANNER) private-code $< $@
$(GEN)/xdg-output-unstable-v1-client-protocol.h: $(PROTO_DIR)/unstable/xdg-output/xdg-output-unstable-v1.xml | $(GEN)
	$(SCANNER) client-header $< $@
$(GEN)/xdg-output-unstable-v1-protocol.c: $(PROTO_DIR)/unstable/xdg-output/xdg-output-unstable-v1.xml | $(GEN)
	$(SCANNER) private-code $< $@
$(GEN)/xdg-shell-client-protocol.h: $(PROTO_DIR)/stable/xdg-shell/xdg-shell.xml | $(GEN)
	$(SCANNER) client-header $< $@
$(GEN)/xdg-shell-protocol.c: $(PROTO_DIR)/stable/xdg-shell/xdg-shell.xml | $(GEN)
	$(SCANNER) private-code $< $@

$(GEN):
	mkdir -p $(GEN)

run: ps3waves
	./ps3waves

# Packaging. PREFIX is where files land (default /usr/local); DESTDIR is prepended for staged
# installs (packaging), e.g. make DESTDIR="$pkgdir" PREFIX=/usr install.
PREFIX  ?= /usr/local
BINDIR  := $(PREFIX)/bin
DATADIR := $(PREFIX)/share

install: ps3waves
	install -Dm755 ps3waves $(DESTDIR)$(BINDIR)/ps3waves
	install -Dm644 examples/config.example $(DESTDIR)$(DATADIR)/ps3waves/config.example
	install -Dm644 examples/ps3waves.service $(DESTDIR)$(DATADIR)/ps3waves/ps3waves.service
	install -Dm644 LICENSE $(DESTDIR)$(DATADIR)/licenses/ps3waves/LICENSE
	install -Dm644 NOTICE $(DESTDIR)$(DATADIR)/licenses/ps3waves/NOTICE

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/ps3waves
	rm -f $(DESTDIR)$(DATADIR)/ps3waves/config.example
	rm -f $(DESTDIR)$(DATADIR)/ps3waves/ps3waves.service
	rm -f $(DESTDIR)$(DATADIR)/licenses/ps3waves/LICENSE
	rm -f $(DESTDIR)$(DATADIR)/licenses/ps3waves/NOTICE

# Copy the user's own firmware resource file to where ps3waves looks for it by default.
# The file is never part of this repository; the user supplies it.
firmware:
	@test -n "$(QRC)" || { echo "usage: make firmware QRC=/path/to/lines.qrc"; exit 1; }
	install -Dm644 "$(QRC)" "$${XDG_DATA_HOME:-$$HOME/.local/share}/ps3waves/lines.qrc"
	@echo "copied to $${XDG_DATA_HOME:-$$HOME/.local/share}/ps3waves/lines.qrc"

clean:
	rm -f ps3waves src/*.o $(GEN)/*

.PHONY: run install uninstall firmware clean
