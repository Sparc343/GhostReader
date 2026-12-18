// Developer test: lay out a Markdown file and paint it to an image with the real software renderer.
//   render_soft in.md out.ppm [width] [dark|light]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "cmark-gfm-core-extensions.h"
#include "cmark-gfm.h"
#include "soft_render.h"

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

    SoftMeasurer meas;
    meas.setFamilies("DejaVu Serif", "DejaVu Sans Mono");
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
    Canvas c;
    c.resize(W, H);
    PaintState st;
    st.layout = &L;
    st.meas = &meas;
    st.theme = &th;
    st.dark = dark;
    paintPage(c, W, H, st, ImageDrawFn());
    FILE *o = fopen(argv[2], "wb");
    fprintf(o, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        unsigned v = c.px[(size_t)i];
        fputc((v >> 16) & 255, o);
        fputc((v >> 8) & 255, o);
        fputc(v & 255, o);
    }
    fclose(o);
    printf("content %d x %d, items %zu\n", L.contentW, L.contentH, L.items.size());
    return 0;
}
