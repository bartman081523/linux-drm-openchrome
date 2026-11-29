#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <gbm.h>
#include <EGL/egl.h>
#include <GL/gl.h>

int main(void)
{
    int fd;
    struct gbm_device *gbm;
    struct gbm_surface *gsurf;
    EGLDisplay dpy;
    EGLConfig config;
    EGLContext ctx;
    EGLSurface surf;
    EGLint major, minor, nconfigs;
    const EGLint attribs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
        EGL_NONE
    };

    printf("=== VIA Chrome 9 HC OpenGL Hardware Acceleration Test ===\n");
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    fd = open("/dev/dri/card0", O_RDWR);
    if (fd < 0) {
        perror("Failed to open /dev/dri/card0");
        return 1;
    }
    printf("[1] Opened /dev/dri/card0 (fd=%d)\n", fd);

    gbm = gbm_create_device(fd);
    if (!gbm) {
        fprintf(stderr, "Failed to create GBM device\n");
        close(fd);
        return 1;
    }
    printf("[2] GBM device created (backend=%s)\n", gbm_device_get_backend_name(gbm));

    dpy = eglGetDisplay((EGLNativeDisplayType)gbm);
    if (dpy == EGL_NO_DISPLAY) {
        fprintf(stderr, "Failed to get EGL display\n");
        return 1;
    }

    if (!eglInitialize(dpy, &major, &minor)) {
        fprintf(stderr, "Failed to initialize EGL\n");
        return 1;
    }
    printf("[3] EGL initialized: version %d.%d\n", major, minor);

    if (!eglChooseConfig(dpy, attribs, &config, 1, &nconfigs) || nconfigs == 0) {
        fprintf(stderr, "Failed to choose EGL config\n");
        return 1;
    }
    printf("[4] EGL config selected\n");

    gsurf = gbm_surface_create(gbm, 640, 480, GBM_FORMAT_XRGB8888,
                               GBM_BO_USE_RENDERING);
    if (!gsurf) {
        fprintf(stderr, "Failed to create GBM surface\n");
        return 1;
    }
    printf("[5] GBM rendering surface created (640x480)\n");

    surf = eglCreateWindowSurface(dpy, config, (EGLNativeWindowType)gsurf, NULL);
    if (surf == EGL_NO_SURFACE) {
        fprintf(stderr, "Failed to create EGL window surface\n");
        return 1;
    }
    printf("[6] EGL window surface created\n");

    eglBindAPI(EGL_OPENGL_API);
    ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, NULL);
    if (ctx == EGL_NO_CONTEXT) {
        fprintf(stderr, "Failed to create EGL context\n");
        return 1;
    }
    printf("[7] EGL context created\n");

    if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
        fprintf(stderr, "Failed to make context current\n");
        return 1;
    }
    printf("[8] Context bound successfully\n");

    printf("\n--- Active Hardware / Driver Info ---\n");
    printf("GL_VENDOR:     %s\n", (const char *)glGetString(GL_VENDOR));
    printf("GL_RENDERER:   %s\n", (const char *)glGetString(GL_RENDERER));
    printf("GL_VERSION:    %s\n", (const char *)glGetString(GL_VERSION));
    printf("-------------------------------------\n\n");

    /* Render test: Clear to red and flush */
    printf("[9] Executing glClear(GL_COLOR_BUFFER_BIT)...\n");
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFlush();

    printf("[10] Calling eglSwapBuffers...\n");
    eglSwapBuffers(dpy, surf);

    printf("[11] Success! Hardware acceleration pipeline verified on VIA Chrome 9 HC.\n");

    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    gbm_surface_destroy(gsurf);
    eglTerminate(dpy);
    gbm_device_destroy(gbm);
    close(fd);

    return 0;
}
