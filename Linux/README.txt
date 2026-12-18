GhostReader for Linux  -  version 0.5.0
===================================
A read-only viewer for .md files, inspired by KDE GhostWriter.
ZERO DEPENDENCIES: the compiled ./GhostReader is ONE static file.  Copy it to any Linux machine (that
has a graphical desktop) and run it - nothing to install, no GTK, no Qt, no fontconfig, no libc version
worries.  (On Wayland-only desktops it runs through XWayland, which every major desktop ships.)
It looks the same as the Windows version: the same layout engine, the same built-in fonts.

HOW IT IS BUILT
  Everything is in the program itself: it speaks the X11 protocol directly (no libX11/xcb), draws all
  text, menus and dialogs with its own software renderer, rasterizes TrueType fonts itself and decodes
  PNG / JPEG / GIF / BMP pictures itself.  Check it any time with:   make check    (or: ldd GhostReader)
  which must say "not a dynamic executable".

BUILD (only needed once, on the machine that compiles it)
  Needs only g++, gcc and make:   Debian/Ubuntu/Mint:  sudo apt install build-essential
  (These are for BUILDING only; a compiled binary runs without them - see "WHAT YOU NEED" below.)
  Then, in this folder:
    make
    ./GhostReader              (or: ./GhostReader /path/file.md)
  The DejaVu Serif / Sans Mono / Sans fonts are built into the program (the files in fonts/ are only
  needed to build; license: fonts/DejaVu-LICENSE.txt).  Nothing is unpacked anywhere.

32-BIT (x86) BUILD  -  the recommended one to hand out
  make M32=1             builds a 32-bit program (objects go to build32/).  It is fully static, so the
                         one file runs on practically any x86 Linux, 32-bit or 64-bit.
  Run 'make clean' before switching between 32 and 64 bit.
  Check the result with:   make check    ("ELF 32-bit ... Intel 80386, statically linked",
                                          "not a dynamic executable")

WHAT YOU NEED TO BUILD  (only on the machine that compiles; NOT for running)
  64-bit build:          g++, gcc, make               sudo apt install build-essential
  32-bit build on a 64-bit Debian/Ubuntu/Mint (adds the 32-bit headers and C library to build with):
                         sudo apt install build-essential gcc-multilib g++-multilib
  32-bit build on a 32-bit (i386) system: plain build-essential is enough.
  Other distros: the equivalents are the 32-bit glibc development files plus a multilib compiler
  (Fedora/RHEL: glibc-devel.i686 libstdc++-devel.i686 glibc-static.i686 libstdc++-static.i686).

WHAT YOU NEED TO RUN A PRE-COMPILED BINARY  (nothing extra)
  The multilib packages, build-essential, GTK, Qt, X11 libraries, fontconfig, even a matching libc:
  NONE of them are needed to run an already compiled GhostReader.  The C library is copied into the
  file when it is built, so the 32-bit program does not look for any 32-bit .so files on the target.
  The target only needs:
    - an x86 CPU and a kernel that runs 32-bit programs (every 32-bit Linux does; stock 64-bit
      Debian/Ubuntu kernels do too.  A few hardened/minimal 64-bit kernels have 32-bit support
      switched off and answer "cannot execute binary file" - use the 64-bit build there), and
    - an X server (or XWayland), i.e. any normal graphical desktop.
  Copy the file, 'chmod +x GhostReader' if needed, and run it.

INSTALL / UNINSTALL / CLEAN
  make                  just builds ./GhostReader (touches nothing else; run it from here)
  sudo make install     installs for everyone under /usr/local: the program (/usr/local/bin/GhostReader),
                        the icon and a program-menu entry (Utilities; also "Open with" for .md files),
                        and puts a launcher WITH the icon on the Desktop of the user who ran it.
                        Without root:  make install PREFIX=$HOME/.local
  sudo make uninstall   removes what install put there (your settings stay).
  sudo make clean       removes EVERYTHING: the build files, the installed program, menu entry, icon and
                        Desktop launcher, ~/.config/GhostReader (settings) and ~/.cache/GhostReader
                        (left by older versions).  Without sudo it removes what it can and says what is left.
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
  Local pictures are shown inline, scaled to fit the window and with the zoom.  Formats: PNG, JPEG
  (baseline and progressive), GIF (first frame) and BMP.  Remote (http) images are not downloaded; they
  appear as their alt text.

FONTS
  Built in: DejaVu Serif (body), DejaVu Sans Mono (code), DejaVu Sans (menus and dialogs).  In
  Settings you can choose any TrueType (.ttf) font installed in /usr/share/fonts, /usr/local/share/fonts,
  ~/.fonts or ~/.local/share/fonts.  OpenType/CFF (.otf) and .ttc collections are not read.

NOTES / LIMITS
  - Menus, the Open dialog, Settings and the pickers are drawn inside the window (no zenity/kdialog needed).
  - Keyboard input: Latin letters, Unicode keysyms and Cyrillic layouts.  There is no input-method (XIM)
    support, so dead keys / compose sequences are not available in the Find and Settings fields.
  - Text is drawn without hinting, in grayscale anti-aliasing.
  - Copying: Ctrl+C uses the normal clipboard; selecting text also sets the middle-click (PRIMARY) selection.

SOURCE FILES
  src/layout.cpp, layout.h   Markdown tree -> positioned text/rectangles (shared with Windows/)
  src/main_x11.cpp           the application: menus, dialogs, scrolling, selection, find, links, settings
  src/ui.cpp, ui.h           the little widget toolkit (buttons, fields, lists, sliders, dialogs)
  src/x11.cpp, x11.h         the X11 protocol client: window, events, keyboard, clipboard, drag and drop
  src/soft_render.cpp        software drawing: shapes, text, pictures, the page painter
  src/soft_text.cpp          font library and text measuring
  src/ttf.cpp                TrueType parser and glyph rasterizer
  src/imgdecode.cpp          PNG / JPEG / GIF / BMP decoders
  src/embedded_fonts.cpp, embedded_icon.cpp   the built-in fonts and icon
  third_party/cmark-gfm      Markdown parser (BSD-2-Clause), shared with Windows/
  test/render_soft.cpp       developer test: paints a .md file to an image without opening a window
