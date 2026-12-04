// embedded_fonts.h - DejaVu Serif / DejaVu Sans Mono, built into the program itself.
#pragma once

// Makes the built-in fonts available to Cairo/fontconfig for this program only.
// The font data lives inside the executable; fontconfig needs real files, so on first run they
// are written to  ~/.cache/GhostReader/fonts/  (re-created automatically if deleted).
void installEmbeddedFonts();
