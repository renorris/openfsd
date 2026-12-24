/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* GLFW's choice of a pixel format on Windows, the original and ours, on the
 * same made-up lists of formats (pixelformat.sh cuts both out of the source).
 * With an accelerated format in the list they must do the same in every case;
 * without one the original gives up and ours takes a software format. */
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h" /* GLFW's: _GLFWfbconfig, _GLFWctxconfig */

/* ---- as much of Windows as the function sees ---- */

typedef struct {
    unsigned dwFlags;
    unsigned char iPixelType, cRedBits, cGreenBits, cBlueBits, cAlphaBits, cDepthBits, cStencilBits;
    unsigned char cAccumRedBits, cAccumGreenBits, cAccumBlueBits, cAccumAlphaBits, cAuxBuffers;
} PIXELFORMATDESCRIPTOR;
#define PFD_DOUBLEBUFFER 0x00000001u
#define PFD_STEREO 0x00000002u
#define PFD_DRAW_TO_WINDOW 0x00000004u
#define PFD_SUPPORT_OPENGL 0x00000020u
#define PFD_GENERIC_FORMAT 0x00000040u
#define PFD_GENERIC_ACCELERATED 0x00001000u
#define PFD_TYPE_RGBA 0
#include "wgl.inc"

#define MOST 24
static PIXELFORMATDESCRIPTOR list[MOST];
static int count, errors;

static struct {
    struct {
        int ARB_pixel_format, ARB_multisample, ARB_framebuffer_sRGB, EXT_framebuffer_sRGB, EXT_colorspace;
    } wgl;
} lib;
struct window {
    struct {
        struct { int dc; } wgl;
    } context;
};

static int DescribePixelFormat(int dc, int i, size_t n, PIXELFORMATDESCRIPTOR *out)
{
    (void)dc;
    (void)n;
    if (out != NULL)
        *out = list[i - 1];
    return count;
}

static int wglGetPixelFormatAttribivARB(int dc, int i, int layer, int n, const int *at, int *v)
{
    const PIXELFORMATDESCRIPTOR *p = &list[i - 1];
    int k;
    for (k = 0; k < n; k++)
        switch (at[k]) {
        case WGL_SUPPORT_OPENGL_ARB: v[k] = (p->dwFlags & PFD_SUPPORT_OPENGL) != 0; break;
        case WGL_DRAW_TO_WINDOW_ARB: v[k] = (p->dwFlags & PFD_DRAW_TO_WINDOW) != 0; break;
        case WGL_PIXEL_TYPE_ARB: v[k] = p->iPixelType == PFD_TYPE_RGBA ? WGL_TYPE_RGBA_ARB : 0; break;
        case WGL_ACCELERATION_ARB:
            v[k] = (p->dwFlags & PFD_GENERIC_FORMAT) && !(p->dwFlags & PFD_GENERIC_ACCELERATED) ? WGL_NO_ACCELERATION_ARB : 0;
            break;
        case WGL_DOUBLE_BUFFER_ARB: v[k] = (p->dwFlags & PFD_DOUBLEBUFFER) != 0; break;
        case WGL_RED_BITS_ARB: v[k] = p->cRedBits; break;
        case WGL_ALPHA_BITS_ARB: v[k] = p->cAlphaBits; break;
        case WGL_DEPTH_BITS_ARB: v[k] = p->cDepthBits; break;
        default: v[k] = 0; break;
        }
    (void)dc;
    (void)layer;
    return 1;
}

void *_glfw_calloc(size_t n, size_t size) { return calloc(n, size); }
void _glfw_free(void *p) { free(p); }
int _glfw_min(int a, int b) { return a < b ? a : b; }
void _glfwInputError(int code, const char *format, ...)
{
    (void)format;
    errors = errors * 31 + code;
}
#define _glfwInputErrorWin32(code, text) _glfwInputError(code, text)

#include "closest.inc"

#undef _glfw
#define _glfw lib
#define _GLFWwindow struct window
#define findPixelFormatAttribValueWGL find_original
#define choosePixelFormatWGL choose_original
#include "choose_original.inc"
#undef findPixelFormatAttribValueWGL
#undef choosePixelFormatWGL
#define findPixelFormatAttribValueWGL find_openfsd
#define choosePixelFormatWGL choose_openfsd
#include "choose_openfsd.inc"

/* ---- the lists ---- */

static unsigned long long seed = 1;
static unsigned draw(unsigned n)
{
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (unsigned)(seed >> 33) % n;
}

static int is_accelerated(const PIXELFORMATDESCRIPTOR *p)
{
    return !(p->dwFlags & PFD_GENERIC_FORMAT) || (p->dwFlags & PFD_GENERIC_ACCELERATED);
}

int main(void)
{
    static const unsigned char bits[] = {0, 5, 8, 8, 10};
    long n, same = 0, taken = 0, none = 0, fails = 0;
    for (n = 0; n < 400000; n++) {
        _GLFWfbconfig want;
        _GLFWctxconfig ctx;
        struct window w;
        int k, driver = 0, soft = 0, a, b, ea, eb;
        int with_driver = (int)draw(2); /* else every format is one of Windows' own */
        memset(&w, 0, sizeof w);
        memset(&want, 0, sizeof want);
        memset(&ctx, 0, sizeof ctx);
        memset(&lib, 0, sizeof lib);
        memset(list, 0, sizeof list);
        ctx.client = GLFW_OPENGL_API;
        want.redBits = want.greenBits = want.blueBits = want.alphaBits = 8; /* GLFW's defaults, as the client asks */
        want.depthBits = 24;
        want.stencilBits = 8;
        want.doublebuffer = GLFW_TRUE;
        lib.wgl.ARB_pixel_format = with_driver && draw(2);
        count = (int)draw(MOST + 1);
        for (k = 0; k < count; k++) {
            PIXELFORMATDESCRIPTOR *p = &list[k];
            p->dwFlags = (draw(8) ? PFD_DRAW_TO_WINDOW : 0) | (draw(8) ? PFD_SUPPORT_OPENGL : 0) |
                         (draw(3) ? PFD_DOUBLEBUFFER : 0) | (draw(9) ? 0 : PFD_STEREO);
            if (!with_driver || draw(2))
                p->dwFlags |= PFD_GENERIC_FORMAT;
            if (with_driver && !draw(4))
                p->dwFlags |= PFD_GENERIC_ACCELERATED;
            p->iPixelType = draw(5) == 0;
            p->cRedBits = p->cGreenBits = p->cBlueBits = bits[draw(5)];
            p->cAlphaBits = draw(2) ? 8 : 0;
            p->cDepthBits = (unsigned char)(8 * draw(5));
            p->cStencilBits = draw(2) ? 8 : 0;
            if ((p->dwFlags & PFD_DRAW_TO_WINDOW) && (p->dwFlags & PFD_SUPPORT_OPENGL)) {
                driver |= is_accelerated(p);
                soft |= !is_accelerated(p) && p->iPixelType == PFD_TYPE_RGBA && (p->dwFlags & PFD_DOUBLEBUFFER);
            }
        }
        errors = 0;
        a = choose_original(&w, &ctx, &want);
        ea = errors;
        errors = 0;
        b = choose_openfsd(&w, &ctx, &want);
        eb = errors;
        if (driver || lib.wgl.ARB_pixel_format) { /* the same choice, or the same refusal */
            fails += a != b || ea != eb;
            same++;
        } else if (soft) { /* one of Windows' own that can be used, where the original has nothing */
            const PIXELFORMATDESCRIPTOR *p = b > 0 && b <= count ? &list[b - 1] : NULL;
            fails += a != 0 || p == NULL || eb != 0 || is_accelerated(p) || p->iPixelType != PFD_TYPE_RGBA ||
                     (p->dwFlags & (PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER)) !=
                         (PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER);
            taken++;
        } else {
            fails += a != 0 || b != 0 || ea != eb;
            none++;
        }
    }
    printf("pixel formats: %ld lists with a driver, the same choice as GLFW's; %ld without, a software format; "
           "%ld with nothing usable; %ld failures\n", same, taken, none, fails);
    return fails != 0 || same < 1000 || taken < 1000 || none < 1000;
}
