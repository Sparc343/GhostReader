// embedded_fonts.h - the DejaVu fonts that are built into the program file.
#pragma once

#include <cstddef>

struct EmbeddedFont {
    const char *file;  // original file name, for information
    const unsigned char *data;
    size_t size;
};

// Returns the table of built-in fonts (valid for the life of the program).
const EmbeddedFont *embeddedFonts(size_t *count);
