/* CONTROL for via_render_falsify.c
 *
 * Same clear-then-readback logic, but through a PBuffer on the *system*
 * Mesa stack (llvmpipe). Purpose: prove the measurement harness itself is
 * sound. If llvmpipe yields magenta pixels, the harness works — and a
 * failure on the OpenChrome stack is a real driver defect, not a test bug.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

#define W 64
#define H 64

int main(void)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC getPlatformDisplay =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");

    EGLDisplay dpy = EGL_NO_DISPLAY;
    if (getPlatformDisplay)
        dpy = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (dpy == EGL_NO_DISPLAY)
        dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);

    EGLint maj, min;
    if (!eglInitialize(dpy, &maj, &min)) {
        printf("eglInitialize failed 0x%x\n", eglGetError());
        return 1;
    }
    printf("EGL %d.%d  vendor=%s\n", maj, min, eglQueryString(dpy, EGL_VENDOR));

    if (!eglBindAPI(EGL_OPENGL_ES_API)) { printf("eglBindAPI failed\n"); return 1; }

    EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg; EGLint n = 0;
    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) {
        printf("eglChooseConfig failed\n"); return 1;
    }

    EGLint pb_attr[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    EGLSurface es = eglCreatePbufferSurface(dpy, cfg, pb_attr);
    if (es == EGL_NO_SURFACE) {
        printf("eglCreatePbufferSurface failed 0x%x\n", eglGetError());
        return 1;
    }

    EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ec = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (ec == EGL_NO_CONTEXT) { printf("eglCreateContext failed\n"); return 1; }
    if (!eglMakeCurrent(dpy, es, es, ec)) { printf("eglMakeCurrent failed 0x%x\n", eglGetError()); return 1; }

    printf("GL_VENDOR   : %s\n", glGetString(GL_VENDOR));
    printf("GL_RENDERER : %s\n", glGetString(GL_RENDERER));

    glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();

    unsigned char px[W * H * 4];
    memset(px, 0x5A, sizeof(px));
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);

    int matches = 0, total = W * H;
    for (int i = 0; i < total; i++)
        if (px[i*4] > 200 && px[i*4+1] < 60 && px[i*4+2] > 200) matches++;

    printf("pixels matching magenta: %d / %d (%.1f%%)\n", matches, total, 100.0*matches/total);
    printf("sample px[0] = %02x %02x %02x %02x\n", px[0], px[1], px[2], px[3]);

    printf("\n%s\n", matches > total/2
           ? "CONTROL PASS - harness measures rendering correctly."
           : "CONTROL FAIL - harness itself is broken (do not trust the via result).");
    return matches > total/2 ? 0 : 2;
}
