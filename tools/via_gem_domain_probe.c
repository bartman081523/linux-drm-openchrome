// via_gem_domain_probe.c — which allocation domains actually yield VRAM?
//
// The 2D engine addresses VRAM by offset (DSTBASE). An earlier test requested
// VRAM but the kernel returned domain 0 (SYSTEM), so the engine's writes could
// not land in the buffer we read back. This probe reports, for every domain
// value our userspace has used historically, what the kernel really hands out.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <drm/drm.h>

#define DRM_VIA_GEM_ALLOC 0x20
#define DRM_VIA_GEM_MMAP 0x21

struct drm_via_gem_alloc {
    uint32_t alignment;
    uint32_t pad;
    uint64_t size;
    uint32_t domain;
    uint32_t handle;
    uint64_t offset;
};

struct drm_via_gem_mmap {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};

#define IOCTL_ALLOC DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_ALLOC, struct drm_via_gem_alloc)
#define IOCTL_MMAP DRM_IOWR(DRM_COMMAND_BASE + DRM_VIA_GEM_MMAP, struct drm_via_gem_mmap)

static const char *dname(uint32_t d) {
    switch (d) {
        case 0: return "SYSTEM";
        case 1: return "TT(agp)";
        case 2: return "VRAM";
        case 4: return "VRAM(flag)";
        default: return "?";
    }
}

int main(void) {
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { printf("RESULT dri-failed %s\n", strerror(errno)); return 1; }

    printf("%-12s %-8s %-10s %-12s %-14s %s\n",
           "request", "result", "handle", "size", "domain_out", "vram_off");
    printf("%s\n", "-------------------------------------------------------------------------------");

    const uint32_t doms[] = {0, 1, 2, 4};
    for (size_t i = 0; i < sizeof(doms) / sizeof(doms[0]); ++i) {
        struct drm_via_gem_alloc al;
        memset(&al, 0, sizeof(al));
        al.size = 256 * 1024;
        al.alignment = 64;
        al.domain = doms[i];
        int rc = ioctl(fd, IOCTL_ALLOC, &al);
        if (rc) {
            printf("%-12s %-8s %s\n", dname(doms[i]), "FAIL", strerror(errno));
            continue;
        }
        struct drm_via_gem_mmap mm;
        memset(&mm, 0, sizeof(mm));
        mm.handle = al.handle;
        int rc2 = ioctl(fd, IOCTL_MMAP, &mm);
        printf("%-12s %-8s %-10u %-12llu %-14s 0x%llx%s\n",
               dname(doms[i]), rc2 ? "MAPFAIL" : "OK", al.handle,
               (unsigned long long)al.size, dname(al.domain),
               (unsigned long long)al.offset,
               (al.domain == 2) ? "   <-- engine-addressable" : "");
    }

    close(fd);
    printf("\nNote: domain_out is what the kernel actually used, not what we asked for.\n");
    return 0;
}
