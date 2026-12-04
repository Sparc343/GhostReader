GhostReader for Linux
=====================
A read-only viewer for .md files, inspired by KDE GhostWriter.  GTK 3 + Cairo; no Qt.
The page is drawn by the same layout engine as the Windows version, with the same built-in fonts.

BUILD
  Needs g++, make, pkg-config and the GTK 3 development files:
    Debian/Ubuntu/Mint:  sudo apt install build-essential pkg-config libgtk-3-dev
    Fedora:              sudo dnf install gcc-c++ make pkgconf-pkg-config gtk3-devel
    Arch:                sudo pacman -S base-devel pkgconf gtk3
  Then, in this folder:
    make
    ./GhostReader              (or: ./GhostReader /path/file.md)

  The program is a single file: DejaVu Serif and DejaVu Sans Mono are built into it (the files in
  fonts/ are only needed to build; license: fonts/DejaVu-LICENSE.txt).  On first run they are
  unpacked to ~/.cache/GhostReader/fonts/ (recreated automatically if you delete it).
  If Noto Serif is installed on your system it is used as the body font; otherwise DejaVu Serif.

32-BIT (x86) BUILD
  make M32=1             builds a 32-bit program (objects go to build32/).  Install it with
                         sudo make install M32=1  (install only copies, so this is the same as plain install
                         once ./GhostReader exists).  Run 'make clean' before switching between 32 and 64 bit.
  Needs the 32-bit toolchain and GTK libraries.  Easiest and most reliable: build on a 32-bit (i386)
  Linux - there plain 'make' already gives a 32-bit program.  On a 64-bit Debian/Ubuntu:
    sudo dpkg --add-architecture i386 && sudo apt update
    sudo apt install gcc-multilib g++-multilib libgtk-3-dev:i386 libfontconfig1-dev:i386
  (some systems refuse to have the amd64 and i386 -dev packages at once; then use a 32-bit system.)
  Check the result with:   file GhostReader     ("ELF 32-bit ... Intel 80386")

INSTALL / UNINSTALL / CLEAN
  make                  just builds ./GhostReader (touches nothing else; run it from here)
  sudo make install     installs for everyone under /usr/local: the program (/usr/local/bin/GhostReader),
                        the icon and a program-menu entry (Utilities; also "Open with" for .md files),
                        and puts a launcher WITH the icon on the Desktop of the user who ran it.
                        Without root:  make install PREFIX=$HOME/.local
  sudo make uninstall   removes what install put there (your settings stay).
  sudo make clean       removes EVERYTHING: the build files, the installed program, menu entry, icon and
                        Desktop launcher, ~/.config/GhostReader (settings) and ~/.cache/GhostReader
                        (unpacked fonts).  Without sudo it removes what it can and says what is left.
  make desktop-entry    manual step for a program you did NOT install: launcher + icon for the
                        ./GhostReader here (or BIN=/path/GhostReader).  No root.  Run it again if you move it.
  (A Linux program file cannot carry an icon itself - the icon shows on a launcher like this.
  The window and taskbar icon are built into the program and always work.)

KEYS (same as Windows)
  Ctrl+O open            F5 / Ctrl+R reload (it also reloads by itself when the file changes)
  Ctrl+W close the document and return to the start screen
  Ctrl+wheel, Ctrl +/-/0 zoom                Ctrl+T dark/light theme
  Ctrl+F find, F3 / Shift+F3 next/previous   F11 full screen (Esc leaves)
  Ctrl+C copy, Ctrl+A select all, double-click = word, triple-click = paragraph
  Ctrl+N narrow reading column               Ctrl+, Settings window
  Alt+Left / Alt+Right (or Backspace, mouse side buttons) back / forward
  Drag a file onto the window to open it.

SETTINGS
  Settings > Preferences... (Ctrl+,): theme, body and code fonts and sizes, ten colors per theme,
  narrow reading column.  Changes show live; OK keeps them, Cancel undoes them, Restore Defaults
  resets everything in the window.
  Everything is stored in ONE file:   ~/.config/GhostReader/settings.conf
  (the equivalent of the Windows registry key).  A color or font you never changed has no entry.
  To forget all settings:  ./GhostReader --reset   (or delete that file).

IMAGES
  Local pictures are shown inline, scaled to fit the window and with the zoom.  Formats are whatever
  gdk-pixbuf can read on your system (PNG, JPEG, GIF [first frame], BMP, TIFF, usually WebP/SVG too).
  Remote (http) images are not downloaded; they appear as their alt text.

LAYOUT
  src/layout.cpp, layout.h   Markdown tree -> positioned text/rectangles (shared with Windows/)
  src/embedded_fonts.cpp     the built-in fonts
  src/cairo_render.cpp       text measuring and page painting with Cairo (no GTK)
  src/main_gtk.cpp           window, menus, dialogs, scrolling, selection, find, links
  third_party/cmark-gfm      Markdown parser (BSD-2-Clause), shared with Windows/
  test/render_cairo.cpp      developer test: paints a .md file to a PNG without opening a window
