// Developer test: lay out a Markdown file and paint it to a PNG with the real Cairo code.
//   render_cairo in.md out.png [width] [dark|light]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "cairo_render.h"
#include "embedded_fonts.h"
#include "cmark-gfm-core-extensions.h"
#include "cmark-gfm.h"

using namespace mdr;

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    int W = argc > 3 ? atoi(argv[3]) : 900;
    bool dark = !(argc > 4 && !strcmp(argv[4], "light"));
    std::ifstream f(argv[1], std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    std::string src = ss.str();

    cmark_gfm_core_extensions_ensure_registered();
    cmark_parser *p = cmark_parser_new(CMARK_OPT_DEFAULT | CMARK_OPT_VALIDATE_UTF8);
    const char *names[] = {"table", "strikethrough", "autolink", "tasklist"};
    for (int i = 0; i < 4; i++) {
        cmark_syntax_extension *e = cmark_find_syntax_extension(names[i]);
        if (e) cmark_parser_attach_syntax_extension(p, e);
    }
    cmark_parser_feed(p, src.data(), src.size());
    cmark_node *doc = cmark_parser_finish(p);
    cmark_parser_free(p);

    installEmbeddedFonts();
    CairoMeasurer meas;
    meas.setFaces("DejaVu Serif", "DejaVu Sans Mono");
    Theme th = dark ? Theme::dark() : Theme::light();
    Options opt;
    opt.bodyPx = opt.codePx = 16;
    opt.pageLeft = 5;
    opt.pageRight = 5 + 10 + 2;
    opt.pageTop = 13;
    opt.pageBottom = 24;
    Layout L;
    buildLayout(L, doc, meas, th, opt, W);
    int H = std::min(L.contentH, 4000);
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
    cairo_t *cr = cairo_create(s);
    PaintState st;
    st.layout = &L;
    st.meas = &meas;
    st.theme = &th;
    st.dark = dark;
    paintPage(cr, W, H, st, ImageDrawFn());
    cairo_surface_write_to_png(s, argv[2]);
    printf("content %d x %d, items %zu\n", L.contentW, L.contentH, L.items.size());
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    return 0;
}
