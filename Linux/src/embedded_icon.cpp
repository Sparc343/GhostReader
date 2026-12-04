#include "embedded_icon.h"

// The PNG is placed inside the executable by the assembler (see the Makefile for the dependency).
__asm__(".section .rodata\n"
        ".balign 16\n"
        ".global gr_icon_png\n"
        "gr_icon_png:\n"
        ".incbin \"res/GhostReader.png\"\n"
        ".global gr_icon_png_end\n"
        "gr_icon_png_end:\n"
        ".byte 0\n"
        ".previous\n");
extern "C" const unsigned char gr_icon_png[];
extern "C" const unsigned char gr_icon_png_end[];

const unsigned char *embeddedIconPng(size_t *size) {
    if (size) *size = (size_t)(gr_icon_png_end - gr_icon_png);
    return gr_icon_png;
}
