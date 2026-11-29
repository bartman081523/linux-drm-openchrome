/* via3d_stage_test.c — run engine-init stages one at a time, with a name in the
 * log before every hardware access.
 *
 * WHY THIS EXISTS
 * ===============
 * Three outages, and only the last one left a usable trace. It read:
 *
 *   [step] open device
 *   [step] read status 0x400
 *   [step] read CR misc 0x430
 *   [step] engine init: 2D reset + viaInitPCIe     <-- died here
 *
 * That step contained two unrelated, suspicious writes (zeroing 0x04..0x40 and
 * writing 0x41c/0x420) plus the whole vendor blob. Knowing the machine died
 * "in engine init" is nearly useless - it narrows nothing.
 *
 * So: one stage per invocation, the stage number flushed to disk BEFORE the
 * write, and the caller runs them one after another. A hang now names its own
 * cause, and the run stops there instead of losing everything.
 *
 *   sudo ./via3d_stage_test 1     # only stage 1
 *   sudo ./via3d_stage_test all   # stages 1..8, stop at the first hang
 *
 * Exit codes: 0 ok, 3 no device, 4 no DRM, 5 alloc failed, 6 unknown stage.
 */

#define _GNU_SOURCE
#include "via3d.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm/drm.h>

#define DRM_VIA_GEM_ALLOC 0x20
#define DRM_VIA_GEM_MMAP 0x21
struct drm_via_gem_alloc { uint32_t alignment; uint32_t pad; uint64_t size;
                           uint32_t domain; uint32_t handle; uint64_t offset; };
struct drm_via_gem_mmap { uint32_t handle; uint32_t pad; uint64_t offset; };
#define IOCTL_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define IOCTL_MMAP  DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP,  struct drm_via_gem_mmap)

static FILE *g_log;

/* Flush the stage name to disk before the write it describes. If the machine
 * dies during that write, this line is the answer. */
static void mark(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("[stage] ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    fflush(stdout);
    if (g_log) {
        va_start(ap, fmt);
        fprintf(g_log, "[stage] ");
        vfprintf(g_log, fmt, ap);
        fprintf(g_log, "\n");
        va_end(ap);
        fflush(g_log);
        fsync(fileno(g_log));
    }
}

static const char *stage_name(int s) {
    switch (s) {
        case 0: return "PROBE: single TRANSET write";
        case 1: return "clear NotTex parameter memory";
        case 2: return "clear texture param memory 0";
        case 3: return "clear texture param memory 1";
        case 4: return "automatic parameter space";
        case 5: return "clear 256-entry parameter RAM";
        case 6: return "hazard table + queue block (queue omitted)";
        case 7: return "opening-state defaults";
        case 8: return "wait for idle";
        default: return "unknown";
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <stage 1..8 | all>\n", argv[0]);
        return 6;
    }
    int one = -1;
    if (strcmp(argv[1], "all") != 0) {
        one = atoi(argv[1]);
        if (one < 0 || one > 8) { fprintf(stderr, "stage must be 0..8\n"); return 6; }
    }

    g_log = fopen("/var/log/via3d-stages.log", "a");
    if (!g_log) g_log = fopen("/tmp/via3d-stages.log", "a");
    if (g_log) {
        fprintf(g_log, "=== run %s, argv=%s ===\n", getenv("PWD") ? "start" : "start", argv[1]);
        fflush(g_log);
        fsync(fileno(g_log));
    }

    int err = 0;
    mark("open device");
    via3d_ctx *ctx = via3d_open(&err);
    if (!ctx) { fprintf(stderr, "via3d_open failed (%d)\n", err); return 3; }

    mark("read engine status 0x400");
    uint32_t st = via3d_status(ctx);
    printf("engine status = 0x%08x (3D %s, 2D %s)\n", st,
           (st & 1u) ? "BUSY" : "IDLE", (st & 2u) ? "BUSY" : "IDLE");

    /* A destination buffer is not needed for the init stages, but allocating one
     * first proves GEM still works after a reboot and gives the draw test
     * something to write into later. */
    int drmfd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (drmfd < 0) { fprintf(stderr, "no /dev/dri/card0\n"); via3d_close(ctx); return 4; }
    struct drm_via_gem_alloc al;
    memset(&al, 0, sizeof(al));
    al.size = 320ull * 200ull * 4ull;
    al.alignment = 64;
    al.domain = 2;
    if (ioctl(drmfd, IOCTL_ALLOC, &al)) {
        fprintf(stderr, "GEM alloc failed: %s\n", strerror(errno));
        via3d_close(ctx);
        return 5;
    }
    mark("gem allocated vram_off=0x%llx", (unsigned long long)al.offset);

    int from = (one < 0) ? 0 : one;
    int to = (one < 0) ? 8 : one;

    for (int s = from; s <= to; ++s) {
        /* The marker goes out BEFORE the write. That ordering is the whole
         * point: if the machine dies inside the stage, this line is on disk. */
        mark("stage %d: %s", s, stage_name(s));
        int rc = via3d_init_stage(ctx, s);
        mark("stage %d returned %d", s, rc);
        if (rc != VIA3D_OK) {
            printf("stage %d failed rc=%d\n", s, rc);
            break;
        }
        printf("stage %d ok\n", s);
    }

    mark("final status read");
    uint32_t st2 = via3d_status(ctx);
    printf("engine status after = 0x%08x (3D %s)\n", st2, (st2 & 1u) ? "BUSY" : "IDLE");

    if (g_log) { fclose(g_log); g_log = NULL; }
    via3d_close(ctx);
    close(drmfd);
    printf("RESULT stages-complete\n");
    return 0;
}
