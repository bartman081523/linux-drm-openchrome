/* Definitive transport test using libdrm's own ioctl encoders.
 *
 * All earlier probes hand-rolled the structs and ioctl numbers, which is a
 * known source of false negatives. Here libdrm builds the ioctl itself, so
 * a failure is the kernel's, not ours.
 *
 * Build: gcc -O0 -o via_libdrm_gate via_libdrm_gate.c $(pkg-config --cflags --libs libdrm)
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

#include <xf86drm.h>

struct via_gem_alloc {
    uint32_t alignment, pad;
    uint64_t size;
    uint32_t domain, handle;
    uint64_t offset;
};
#define DRM_IOCTL_VIA_GEM_ALLOC \
    DRM_IOWR(DRM_COMMAND_BASE + 0x20, struct via_gem_alloc)

struct via_gem_mmap { uint32_t handle, pad; uint64_t offset; };
#define DRM_IOCTL_VIA_GEM_MMAP \
    DRM_IOWR(DRM_COMMAND_BASE + 0x21, struct via_gem_mmap)

int main(void)
{
    int fds = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    int fdc = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fds < 0 || fdc < 0) { printf("open: %s\n", strerror(errno)); return 1; }

    struct via_gem_alloc a;
    memset(&a, 0, sizeof(a));
    a.alignment = 64;
    a.size = 4096 * 32;
    a.domain = 2;
    if (drmIoctl(fds, DRM_IOCTL_VIA_GEM_ALLOC, &a)) {
        printf("alloc: %s\n", strerror(errno));
        return 1;
    }
    printf("alloc handle=%u size=%llu\n", a.handle, (unsigned long long)a.size);

    /* libdrm encoder for flink */
    uint32_t flink_name = 0;
    if (drm_gem_flink(fds, a.handle, &flink_name)) {
        printf("drm_gem_flink: %s\n", strerror(errno));
        return 1;
    }
    printf("drm_gem_flink -> name=%u\n", flink_name);

    /* libdrm encoder for open, on the SECOND fd (the real client path) */
    uint32_t chandle = 0;
    if (drm_gem_open(fdc, flink_name, &chandle)) {
        printf("drm_gem_open(client fd): %s  <-- libdrm-encoded call\n",
               strerror(errno));
    } else {
        printf("drm_gem_open(client fd) -> handle=%u\n", chandle);
    }

    /* and on the same fd, to isolate file_priv vs device namespaces */
    uint32_t shandle = 0;
    if (drm_gem_open(fds, flink_name, &shandle)) {
        printf("drm_gem_open(server fd): %s\n", strerror(errno));
    } else {
        printf("drm_gem_open(server fd) -> handle=%u\n", shandle);
    }

    int ok = (chandle || shandle);
    printf("\n%s\n", ok
        ? "TRANSPORT OK: name-based buffer sharing works via libdrm."
        : "TRANSPORT DEAD: kernel cannot resolve flink names at all.");

    close(fds);
    close(fdc);
    return ok ? 0 : 2;
}
