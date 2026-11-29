/* Does the DRI2 GLX path actually render, or only negotiate?
 *
 * Clears the window through GLX to magenta, reads the pixels back with
 * glReadPixels, and reports how many match. Then the same via the X screen
 * (XGetImage) so a compositor cannot mask the result.
 *
 * Built against the old Mesa (10.5) client, which speaks DRI2.
 *
 * gcc -O0 -o glx_render_falsify glx_render_falsify.c \
 *     -I/opt/mesa-openchrome/include -L/opt/mesa-openchrome/lib \
 *     -lGL -lX11
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <GL/glx.h>
#include <GL/gl.h>

#define W 96
#define H 96

int main(void)
{
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) { printf("cannot open display\n"); return 1; }

    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);

    int attribs[] = {
        GLX_RGBA, GLX_DOUBLEBUFFER,
        GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8,
        None
    };
    XVisualInfo *vi = glXChooseVisual(dpy, screen, attribs);
    if (!vi) { printf("glXChooseVisual failed\n"); return 1; }

    XSetWindowAttributes swa;
    swa.colormap = XCreateColormap(dpy, root, vi->visual, AllocNone);
    swa.background_pixel = 0;
    swa.border_pixel = 0;
    swa.event_mask = ExposureMask | StructureNotifyMask;

    Window win = XCreateWindow(dpy, root, 0, 0, W, H, 0, vi->depth,
                               InputOutput, vi->visual,
                               CWColormap | CWBackPixel | CWBorderPixel, &swa);
    XMapWindow(dpy, win);
    XSync(dpy, False);
    usleep(400000);

    GLXContext ctx = glXCreateContext(dpy, vi, NULL, True);
    if (!ctx) { printf("glXCreateContext failed\n"); return 1; }
    if (!glXMakeCurrent(dpy, win, ctx)) { printf("glXMakeCurrent failed\n"); return 1; }

    printf("GL_VENDOR   : %s\n", glGetString(GL_VENDOR));
    printf("GL_RENDERER : %s\n", glGetString(GL_RENDERER));
    printf("GL_VERSION  : %s\n", glGetString(GL_VERSION));

    /* Draw: clear to magenta */
    glViewport(0, 0, W, H);
    glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();

    GLenum e = glGetError();
    printf("glGetError  : 0x%x %s\n", e, e ? "ERROR" : "(clean)");

    /* Read back through GL */
    unsigned char px[W * H * 4];
    memset(px, 0x5A, sizeof(px));
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);

    int matches = 0, total = W * H;
    for (int i = 0; i < total; i++)
        if (px[i*4] > 200 && px[i*4+1] < 60 && px[i*4+2] > 200) matches++;

    printf("glReadPixels magenta : %d/%d (%.1f%%)\n",
           matches, total, 100.0 * matches / total);
    printf("  sample px[0] = %02x %02x %02x %02x\n", px[0], px[1], px[2], px[3]);

    /* Second, independent check: read the window through X */
    XImage *img = XGetImage(dpy, win, 0, 0, W, H, AllPlanes, ZPixmap);
    if (img) {
        int xm = 0;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                unsigned long p = XGetPixel(img, x, y);
                int r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
                if (r > 200 && g < 60 && b > 200) xm++;
            }
        printf("XGetImage magenta    : %d/%d (%.1f%%)\n",
               xm, total, 100.0 * xm / total);
        XDestroyImage(img);
        if (xm > total / 2) matches = xm;
    }

    printf("\n%s\n", matches > total / 2
        ? "RESULT: RENDERS - the DRI2 path produces pixels."
        : "RESULT: NEGOTIATES ONLY - no pixels reached the window.");

    glXMakeCurrent(dpy, None, NULL);
    glXDestroyContext(dpy, ctx);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return matches > total / 2 ? 0 : 2;
}
