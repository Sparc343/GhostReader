# Makefile for GhostReader on Linux (GTK 3 + Cairo).
#
# Needs: g++, make, pkg-config and the GTK 3 development files, e.g.
#   Debian/Ubuntu/Mint:  sudo apt install build-essential pkg-config libgtk-3-dev
#   Fedora:              sudo dnf install gcc-c++ make pkgconf-pkg-config gtk3-devel
#   Arch:                sudo pacman -S base-devel pkgconf gtk3
# Then run:   make        ->  ./GhostReader
#
#   make                    JUST builds ./GhostReader - touches nothing else.
#   make M32=1              same, but a 32-bit (x86) program (then: sudo make install M32=1).
#   sudo make install       installs for everyone: program, icon and menu entry under /usr/local
#                           (or: make install PREFIX=$HOME/.local, no sudo), and puts a launcher with
#                           the icon on the Desktop of the user who ran it.
#   sudo make uninstall     undoes 'install'.
#   sudo make clean         removes EVERYTHING: the build, everything 'install' / 'desktop-entry'
#                           put anywhere, plus GhostReader's saved settings and its font cache.
#   make desktop-entry      manual step only: launcher for a program that is NOT installed
#                           (default: the ./GhostReader here; or BIN=/path/GhostReader).
#                           No root needed.  'make install' already does this for the installed copy.

CC       = gcc
CXX      = g++
PREFIX  ?= /usr/local
BIN     ?= $(CURDIR)/GhostReader

CMARK    = third_party/cmark-gfm
OBJDIR   = build

# 32-bit (x86) build instead of 64-bit:   make M32=1      (see README.txt for the 32-bit packages)
ifeq ($(M32),1)
ARCH     = -m32
OBJDIR   = build32
PKGCONF  = PKG_CONFIG_LIBDIR=/usr/lib/i386-linux-gnu/pkgconfig:/usr/share/pkgconfig pkg-config
else
ARCH     =
PKGCONF  = pkg-config
endif

PKGS     = gtk+-3.0 fontconfig
CFLAGS   = $(ARCH) -O2 -std=gnu99 -w -I$(CMARK)
CXXFLAGS = $(ARCH) -g -O2 -std=c++17 -Wall -Wextra -Isrc -I$(CMARK) $(shell $(PKGCONF) --cflags $(PKGS))
LDFLAGS  = $(ARCH) -rdynamic
LIBS     = $(shell $(PKGCONF) --libs $(PKGS)) -lm

CMARK_SRCS = $(wildcard $(CMARK)/*.c)
CMARK_OBJS = $(patsubst $(CMARK)/%.c,$(OBJDIR)/cmark/%.o,$(CMARK_SRCS))
APP_OBJS   = $(OBJDIR)/layout.o $(OBJDIR)/cairo_render.o $(OBJDIR)/embedded_fonts.o $(OBJDIR)/embedded_icon.o $(OBJDIR)/main_gtk.o

all: GhostReader

GhostReader: $(CMARK_OBJS) $(APP_OBJS)
	$(CXX) -o $@ $^ $(LDFLAGS) $(LIBS)

$(OBJDIR)/cmark/%.o: $(CMARK)/%.c | $(OBJDIR)/cmark
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/embedded_fonts.o: src/embedded_fonts.cpp src/embedded_fonts.h fonts/*.ttf | $(OBJDIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJDIR)/embedded_icon.o: src/embedded_icon.cpp src/embedded_icon.h res/GhostReader.png | $(OBJDIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJDIR)/%.o: src/%.cpp src/layout.h src/cairo_render.h | $(OBJDIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OBJDIR) $(OBJDIR)/cmark:
	mkdir -p $@

# ---- who is installing: the real user, even under sudo -------------------------------------------
REAL_USER ?= $(if $(SUDO_USER),$(SUDO_USER),$(shell id -un))
REAL_HOME ?= $(if $(SUDO_USER),$(shell getent passwd $(SUDO_USER) | cut -d: -f6),$(HOME))
DESKTOP_DIR ?= $(shell d="$$(HOME='$(REAL_HOME)' xdg-user-dir DESKTOP 2>/dev/null)"; \
                 { [ -n "$$d" ] && [ "$$d" != "$(REAL_HOME)" ]; } || d="$(REAL_HOME)/Desktop"; echo "$$d")
SYS_ICON  = $(PREFIX)/share/icons/hicolor/256x256/apps/GhostReader.png
SYS_MENU  = $(PREFIX)/share/applications/GhostReader.desktop
SYS_BIN   = $(PREFIX)/bin/GhostReader
USR_ICON  = $(REAL_HOME)/.local/share/icons/hicolor/256x256/apps/GhostReader.png
USR_MENU  = $(REAL_HOME)/.local/share/applications/GhostReader.desktop
USR_DESK  = $(DESKTOP_DIR)/GhostReader.desktop
USR_CONF  = $(REAL_HOME)/.config/GhostReader
USR_CACHE = $(REAL_HOME)/.cache/GhostReader

# ---- install: program + icon + menu entry (for everyone) + Desktop launcher (for you) -------------
install: GhostReader
	@mkdir -p "$(PREFIX)/bin" 2>/dev/null; [ -w "$(PREFIX)/bin" ] || { \
	  echo "Cannot write to $(PREFIX).  Run:  sudo make install   (or: make install PREFIX=$$HOME/.local)"; exit 1; }
	install -Dm755 GhostReader "$(SYS_BIN)"
	install -Dm644 res/GhostReader.png "$(SYS_ICON)"
	install -Dm644 GhostReader.desktop "$(SYS_MENU)"
	sed -i 's|^Exec=.*|Exec="$(SYS_BIN)" %f|' "$(SYS_MENU)"
	@gtk-update-icon-cache -q -t "$(PREFIX)/share/icons/hicolor" 2>/dev/null || true
	@update-desktop-database "$(PREFIX)/share/applications" 2>/dev/null || true
	@if [ -d "$(DESKTOP_DIR)" ]; then \
	  sed -e 's|^Exec=.*|Exec="$(SYS_BIN)" %f|' -e 's|^Icon=.*|Icon=$(SYS_ICON)|' GhostReader.desktop > "$(USR_DESK)"; \
	  chmod 755 "$(USR_DESK)"; \
	  if [ -n "$(SUDO_USER)" ]; then chown "$(SUDO_USER)": "$(USR_DESK)"; fi; \
	  echo "Launcher placed on the Desktop: $(USR_DESK)"; \
	else echo "(No Desktop folder found at $(DESKTOP_DIR): menu entry only.)"; fi
	@echo "Installed: $(SYS_BIN)  - in the program menu (Utilities) and under 'Open with' for .md files."

# ---- manual step: launcher for a copy that is NOT installed (needs no root) -----------------------
# Everything goes under ~/.local, plus a launcher on the Desktop.  Run it again if you move the program.
desktop-entry:
	@test -x "$(BIN)" || { echo "Build first (make), or give the program's location: make desktop-entry BIN=/path/GhostReader"; exit 1; }
	install -Dm644 res/GhostReader.png "$(USR_ICON)"
	mkdir -p "$(REAL_HOME)/.local/share/applications"
	sed -e 's|^Exec=.*|Exec="$(BIN)" %f|' -e 's|^Icon=.*|Icon=$(USR_ICON)|' GhostReader.desktop > "$(USR_MENU)"
	chmod 755 "$(USR_MENU)"
	@if [ -d "$(DESKTOP_DIR)" ]; then cp "$(USR_MENU)" "$(USR_DESK)"; chmod 755 "$(USR_DESK)"; \
	  echo "Launcher placed on the Desktop: $(USR_DESK)"; fi
	@gtk-update-icon-cache -q -t "$(REAL_HOME)/.local/share/icons/hicolor" 2>/dev/null || true
	@update-desktop-database "$(REAL_HOME)/.local/share/applications" 2>/dev/null || true
	@echo "Done. GhostReader is in your program menu (Utilities) and on the Desktop."

# ---- uninstall: everything install / desktop-entry created (not your settings) --------------------
uninstall: uninstall-user uninstall-system

uninstall-user:
	rm -f "$(USR_DESK)" "$(USR_MENU)" "$(USR_ICON)"
	@update-desktop-database "$(REAL_HOME)/.local/share/applications" 2>/dev/null || true
	@h="$(REAL_HOME)/.local/share/icons/hicolor"; \
	if [ ! -f "$$h/index.theme" ]; then rm -f "$$h/icon-theme.cache"; fi; \
	rmdir "$$h/256x256/apps" "$$h/256x256" "$$h" 2>/dev/null || true; \
	[ -d "$$h" ] && gtk-update-icon-cache -q -t "$$h" 2>/dev/null || true

uninstall-system:
	@rm -f "$(SYS_BIN)" "$(SYS_MENU)" "$(SYS_ICON)" 2>/dev/null; \
	if [ -e "$(SYS_BIN)" ] || [ -e "$(SYS_MENU)" ] || [ -e "$(SYS_ICON)" ]; then \
	  echo "NOTE: files under $(PREFIX) are still there (need root).  Run:  sudo make uninstall"; \
	else echo "Nothing left under $(PREFIX)."; fi
	@update-desktop-database "$(PREFIX)/share/applications" 2>/dev/null || true
	@gtk-update-icon-cache -q -t "$(PREFIX)/share/icons/hicolor" 2>/dev/null || true

# ---- clean: the build AND everything GhostReader ever put on this computer ------------------------
clean: uninstall
	rm -rf build build32 GhostReader
	rm -rf "$(USR_CONF)" "$(USR_CACHE)"
	@echo "Clean: build files, installed files, launchers, saved settings and font cache are gone."

.PHONY: all install desktop-entry uninstall uninstall-user uninstall-system clean
