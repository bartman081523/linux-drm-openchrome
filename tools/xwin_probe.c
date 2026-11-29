// xwin_probe.c — find a window by name, report geometry, dump its pixels.
//
// Purpose: verify from the inside whether the app's window really contains the
// rendered image. Uses XGetImage on the window itself, so window manager
// placement and desktop compositing cannot be mistaken for a render failure.

#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Window find_by_name(Display *d, Window w, const char *needle, int depth) {
    if (depth > 6) return 0;
    char *name = NULL;
    if (XFetchName(d, w, &name) && name) {
        int hit = (strstr(name, needle) != NULL);
        printf("%*s[0x%lx] name=\"%s\"%s\n", depth * 2, "", (unsigned long)w, name, hit ? "  <== MATCH" : "");
        XFree(name);
        if (hit) return w;
    }
    Window root, parent, *kids = NULL;
    unsigned int n = 0;
    if (!XQueryTree(d, w, &root, &parent, &kids, &n)) return 0;
    Window found = 0;
    for (unsigned int i = 0; i < n && !found; ++i) found = find_by_name(d, kids[i], needle, depth + 1);
    if (kids) XFree(kids);
    return found;
}

int main(int argc, char **argv) {
    const char *needle = (argc > 1) ? argv[1] : "Mandelbulber";
    Display *d = XOpenDisplay(NULL);
    if (!d) { printf("RESULT no-display\n"); return 1; }

    Window w = find_by_name(d, DefaultRootWindow(d), needle, 0);
    if (!w) { printf("RESULT window-not-found\n"); return 2; }

    XWindowAttributes a;
    if (!XGetWindowAttributes(d, w, &a)) { printf("RESULT no-attributes\n"); return 3; }
    printf("\nwindow 0x%lx geom %dx%d at %d,%d  mapped=%d  viewable=%d depth=%d\n",
           (unsigned long)w, a.width, a.height, a.x, a.y, a.map_state == IsViewable,
           a.map_state == IsViewable, a.depth);

    Window child;
    int rx = 0, ry = 0;
    XTranslateCoordinates(d, w, DefaultRootWindow(d), 0, 0, &rx, &ry, &child);
    printf("root coords: %d,%d\n", rx, ry);

    XImage *im = XGetImage(d, w, 0, 0, (unsigned)a.width, (unsigned)a.height, AllPlanes, ZPixmap);
    if (!im) { printf("RESULT getimage-failed\n"); return 4; }

    long n = 0, dark = 0, bright = 0;
    double sum = 0, sum2 = 0;
    int colors = 0;
    unsigned long seen[4096];
    for (int y = 0; y < im->height; y += 2) {
        for (int x = 0; x < im->width; x += 2) {
            unsigned long p = XGetPixel(im, x, y) & 0x00FFFFFFUL;
            double r = (double)((p >> 16) & 0xFF);
            double g = (double)((p >> 8) & 0xFF);
            double b = (double)(p & 0xFF);
            double lum = 0.299 * r + 0.587 * g + 0.114 * b;
            sum += lum; sum2 += lum * lum; ++n;
            if (lum < 60) ++dark;
            if (lum > 150) ++bright;
            if (colors < 4096) {
                int dup = 0;
                for (int k = 0; k < colors; ++k) if (seen[k] == p) { dup = 1; break; }
                if (!dup) seen[colors++] = p;
            }
        }
    }
    double mean = sum / (double)n;
    double sd = 0;
    if (n > 1) sd = (sum2 / (double)n) - mean * mean;
    if (sd > 0) sd = (sd > 0) ? __builtin_sqrt(sd) : 0;

    // centre pixel
    unsigned long c = XGetPixel(im, im->width / 2, im->height / 2) & 0x00FFFFFFUL;
    printf("sampled px      : %ld\n", n);
    printf("luma mean/stdev : %.1f / %.1f\n", mean, sd);
    printf("dark(<60)       : %.1f%%   bright(>150): %.1f%%\n", 100.0 * dark / (double)n, 100.0 * bright / (double)n);
    printf("distinct colors : %d%s\n", colors, colors >= 4096 ? "+ (capped)" : "");
    printf("centre pixel    : 0x%06lx\n", c);

    XDestroyImage(im);
    XCloseDisplay(d);

    if (sd > 8.0 && colors > 32) printf("\nRESULT WINDOW_HAS_IMAGE stdev=%.1f colors=%d\n", sd, colors);
    else printf("\nRESULT WINDOW_FLAT stdev=%.1f colors=%d\n", sd, colors);
    return 0;
}
