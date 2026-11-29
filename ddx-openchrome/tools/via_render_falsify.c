/* Falsification test: does the OpenChrome Gallium driver actually render?
 *
 * Clears the surface to a known colour, reads the buffer back, and reports
 * the observed pixels. If the driver is a skeleton (empty clear/draw stubs),
 * the pixels will NOT match the requested colour.
 *
 * This distinguishes real rendering from a working EGL/GBM plumbing shell.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#include <gbm.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

#define W 64
#define H 64

int main(void)
{
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { printf("open drm failed: %s\n", strerror(errno)); return 1; }

    struct gbm_device *gbm = gbm_create_device(fd);
    if (!gbm) { printf("gbm_create_device failed\n"); return 1; }

    struct gbm_surface *surf =
        gbm_surface_create(gbm, W, H, GBM_FORMAT_XRGB8888,
                           GBM_BO_USE_RENDERING | GBM_BO_USE_LINEAR);
    if (!surf) { printf("gbm_surface_create failed\n"); return 1; }

    EGLDisplay dpy = eglGetDisplay((EGLNativeDisplayType)gbm);
    EGLint maj, min;
    if (!eglInitialize(dpy, &maj, &min)) { printf("eglInitialize failed\n"); return 1; }
    printf("EGL %d.%d\n", maj, min);

    if (!eglBindAPI(EGL_OPENGL_ES_API)) { printf("eglBindAPI failed\n"); return 1; }

    EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg; EGLint n = 0;
    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) {
        printf("eglChooseConfig failed\n"); return 1;
    }

    EGLSurface es = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)surf, NULL);
    if (es == EGL_NO_SURFACE) { printf("eglCreateWindowSurface failed 0x%x\n", eglGetError()); return 1; }

    EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ec = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (ec == EGL_NO_CONTEXT) { printf("eglCreateContext failed 0x%x\n", eglGetError()); return 1; }

    if (!eglMakeCurrent(dpy, es, es, ec)) { printf("eglMakeCurrent failed 0x%x\n", eglGetError()); return 1; }

    printf("GL_VENDOR   : %s\n", glGetString(GL_VENDOR));
    printf("GL_RENDERER : %s\n", glGetString(GL_RENDERER));
    printf("GL_VERSION  : %s\n", glGetString(GL_VERSION));

    /* --- The decisive step: clear to magenta and read it back --- */
    const GLfloat target[4] = { 1.0f, 0.0f, 1.0f, 1.0f }; /* magenta */
    glClearColor(target[0], target[1], target[2], target[3]);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();

    GLenum gerr = glGetError();
    printf("glGetError after clear: 0x%x %s\n", gerr, gerr ? "ERROR" : "(clean)");

    /* Read back through the GL pipeline */
    unsigned char px[W * H * 4];
    memset(px, 0x5A, sizeof(px));
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);

    int matches = 0, total = W * H;
    int first_nonzero = -1;
    for (int i = 0; i < total; i++) {
        unsigned char r = px[i * 4 + 0], g = px[i * 4 + 1],
                      b = px[i * 4 + 2], a = px[i * 4 + 3];
        if (r > 200 && g < 60 && b > 200)
            matches++;
        if (first_nonzero < 0 && (r | g | b))
            first_nonzero = i;
    }
    printf("pixels matching magenta: %d / %d (%.1f%%)\n",
           matches, total, 100.0 * matches / total);
    printf("first non-black pixel index: %d\n", first_nonzero);
    printf("sample px[0]   = %02x %02x %02x %02x\n", px[0], px[1], px[2], px[3]);
    printf("sample px[mid] = %02x %02x %02x %02x\n",
           px[(total/2)*4], px[(total/2)*4+1], px[(total/2)*4+2], px[(total/2)*4+3]);

    /* Also inspect the GBM buffer directly, bypassing the GL read path */
    struct gbm_bo *bo = gbm_surface_lock_front_buffer(surf);
    if (bo) {
        uint32_t stride = 0;
        void *map = gbm_bo_map(bo, 0, 0, W, H, GBM_BO_TRANSFER_READ, &stride, NULL);
        if (map) {
            unsigned char *p = map;
            unsigned int b32; memcpy(&b32, p, 4);
            printf("GBM front buffer: stride=%u px0=0x%08x\n", stride, b32);
            gbm_bo_unmap(bo, NULL);
        } else {
            printf("gbm_bo_map unavailable\n");
        }
        gbm_surface_release_buffer(surf, bo);
    }

    if (matches > total / 2) {
        printf("\nRESULT: RENDERS  - driver produces the requested colour.\n");
        return 0;
    }
    printf("\nRESULT: DOES NOT RENDER - clear() did not reach the surface.\n");
    printf("        DRI2/GLX would report 'Accelerated: yes' while drawing nothing.\n");
    return 2;
}
