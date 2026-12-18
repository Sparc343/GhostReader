#include "embedded_fonts.h"

// The font files (from fonts/ in the source tree) are placed inside the executable by the assembler:
// nothing needs to be installed or unpacked anywhere.
#define EMBED(sym, path)                                      \
    __asm__(".section .rodata\n"                              \
            ".balign 16\n"                                    \
            ".global " #sym "\n" #sym ":\n"                   \
            ".incbin \"" path "\"\n"                          \
            ".global " #sym "_end\n" #sym "_end:\n"           \
            ".byte 0\n"                                       \
            ".previous\n");                                   \
    extern "C" const unsigned char sym[];                     \
    extern "C" const unsigned char sym##_end[];

EMBED(gr_font_serif, "fonts/DejaVuSerif.ttf")
EMBED(gr_font_serif_b, "fonts/DejaVuSerif-Bold.ttf")
EMBED(gr_font_serif_i, "fonts/DejaVuSerif-Italic.ttf")
EMBED(gr_font_serif_bi, "fonts/DejaVuSerif-BoldItalic.ttf")
EMBED(gr_font_mono, "fonts/DejaVuSansMono.ttf")
EMBED(gr_font_mono_b, "fonts/DejaVuSansMono-Bold.ttf")
EMBED(gr_font_mono_i, "fonts/DejaVuSansMono-Oblique.ttf")
EMBED(gr_font_mono_bi, "fonts/DejaVuSansMono-BoldOblique.ttf")
EMBED(gr_font_sans, "fonts/DejaVuSans.ttf")
EMBED(gr_font_sans_b, "fonts/DejaVuSans-Bold.ttf")

#define ENTRY(file, sym) {file, sym, (size_t)(sym##_end - sym)}

const EmbeddedFont *embeddedFonts(size_t *count) {
    static const EmbeddedFont fonts[] = {
        ENTRY("DejaVuSerif.ttf", gr_font_serif),
        ENTRY("DejaVuSerif-Bold.ttf", gr_font_serif_b),
        ENTRY("DejaVuSerif-Italic.ttf", gr_font_serif_i),
        ENTRY("DejaVuSerif-BoldItalic.ttf", gr_font_serif_bi),
        ENTRY("DejaVuSansMono.ttf", gr_font_mono),
        ENTRY("DejaVuSansMono-Bold.ttf", gr_font_mono_b),
        ENTRY("DejaVuSansMono-Oblique.ttf", gr_font_mono_i),
        ENTRY("DejaVuSansMono-BoldOblique.ttf", gr_font_mono_bi),
        ENTRY("DejaVuSans.ttf", gr_font_sans),
        ENTRY("DejaVuSans-Bold.ttf", gr_font_sans_b),
    };
    if (count) *count = sizeof fonts / sizeof fonts[0];
    return fonts;
}
