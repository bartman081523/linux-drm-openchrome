/* Probe the real VIA DRM KMS/GEM ABI of the running kernel.
 * Struct layouts taken verbatim from
 *   /usr/lib/modules/<ver>/build/include/uapi/drm/via_drm.h
 * Result decides whether hardware-buffered DRI2 is feasible.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <stdint.h>

#define DRM_IOCTL_BASE   'd'
#define DRM_COMMAND_BASE 0x40

struct via_gem_alloc {
    uint32_t alignment;
    uint32_t pad;
    uint64_t size;
    uint32_t domain;
    uint32_t handle;
    uint64_t offset;
};

struct via_gem_mmap {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};

struct drm_version_ {
    int version_major, version_minor, version_patchlevel;
    size_t name_len, date_len, desc_len;
    char *name, *date, *desc;
};

#define IOWR(nr, t) _IOWR(DRM_IOCTL_BASE, nr, t)

int main(void)
{
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { printf("open: %s\n", strerror(errno)); return 1; }

    struct drm_version_ v;
    memset(&v, 0, sizeof(v));
    char name[64] = {0};
    v.name = name; v.name_len = sizeof(name) - 1;
    if (ioctl(fd, IOWR(0x00, struct drm_version_), &v) == 0)
        printf("DRM %d.%d.%d name=%s\n",
               v.version_major, v.version_minor, v.version_patchlevel, name);
    else
        printf("VERSION ioctl: %s\n", strerror(errno));

    unsigned domains[] = { 2, 1 };
    const char *dname[] = { "VRAM", "TT" };

    for (int i = 0; i < 2; i++) {
        struct via_gem_alloc a;
        memset(&a, 0, sizeof(a));
        a.alignment = 64;
        a.size = 4096 * 64;
        a.domain = domains[i];

        int r = ioctl(fd, IOWR(DRM_COMMAND_BASE + 0x20, struct via_gem_alloc), &a);
        printf("GEM_ALLOC domain=%s: rc=%d %s", dname[i], r, r ? strerror(errno) : "OK\n");
        if (r) continue;
        printf("   size=%llu handle=%u domain=0x%x offset=0x%llx\n",
               (unsigned long long)a.size, a.handle, a.domain,
               (unsigned long long)a.offset);

        struct via_gem_mmap m;
        memset(&m, 0, sizeof(m));
        m.handle = a.handle;
        r = ioctl(fd, IOWR(DRM_COMMAND_BASE + 0x21, struct via_gem_mmap), &m);
        printf("GEM_MMAP: rc=%d %s", r, r ? strerror(errno) : "OK\n");
        if (r) continue;
        printf("   mmap offset=0x%llx\n", (unsigned long long)m.offset);

        void *p = mmap(NULL, a.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, m.offset);
        if (p == MAP_FAILED) {
            printf("   mmap() FAILED: %s\n", strerror(errno));
            continue;
        }
        volatile unsigned char *b = p;
        b[0] = 0xAB;
        b[a.size - 1] = 0xCD;
        printf("   mmap OK, write/readback 0x%02x 0x%02x\n", b[0], b[a.size - 1]);
        munmap(p, a.size);
    }

    close(fd);
    return 0;
}
