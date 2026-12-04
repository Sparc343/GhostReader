#include "embedded_fonts.h"

#include <fontconfig/fontconfig.h>
#include <glib.h>
#include <glib/gstdio.h>

#include <string>

// The font files (from fonts/ in the source tree) are placed inside the executable by the assembler.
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

namespace {
struct Embedded {
    const char *file;
    const unsigned char *start;
    const unsigned char *end;
};
}  // namespace

void installEmbeddedFonts() {
    const Embedded fonts[] = {
        {"DejaVuSerif.ttf", gr_font_serif, gr_font_serif_end},
        {"DejaVuSerif-Bold.ttf", gr_font_serif_b, gr_font_serif_b_end},
        {"DejaVuSerif-Italic.ttf", gr_font_serif_i, gr_font_serif_i_end},
        {"DejaVuSerif-BoldItalic.ttf", gr_font_serif_bi, gr_font_serif_bi_end},
        {"DejaVuSansMono.ttf", gr_font_mono, gr_font_mono_end},
        {"DejaVuSansMono-Bold.ttf", gr_font_mono_b, gr_font_mono_b_end},
        {"DejaVuSansMono-Oblique.ttf", gr_font_mono_i, gr_font_mono_i_end},
        {"DejaVuSansMono-BoldOblique.ttf", gr_font_mono_bi, gr_font_mono_bi_end},
    };
    const char *cache = g_get_user_cache_dir();
    std::string dir = std::string(cache ? cache : "/tmp") + "/GhostReader/fonts";
    g_mkdir_with_parents(dir.c_str(), 0700);
    for (size_t i = 0; i < sizeof fonts / sizeof fonts[0]; i++) {
        std::string path = dir + "/" + fonts[i].file;
        gsize size = (gsize)(fonts[i].end - fonts[i].start);
        GStatBuf st;
        bool ok = g_stat(path.c_str(), &st) == 0 && (gsize)st.st_size == size;
        if (!ok) ok = g_file_set_contents(path.c_str(), (const gchar *)fonts[i].start, (gssize)size, NULL) != FALSE;
        if (ok) FcConfigAppFontAddFile(NULL, (const FcChar8 *)path.c_str());
    }
}
