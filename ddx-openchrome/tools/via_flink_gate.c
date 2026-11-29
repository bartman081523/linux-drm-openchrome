/* Gate probe: can two processes share a buffer via GEM flink/name?
 *
 * DRI2 buffer sharing requires that the DDX allocates a BO and the client
 * (a different process) can open the *same* buffer. The classic DRI2
 * mechanism is DRI2Buffer.name == GEM flink name, which the client resolves
 * with DRM_IOCTL_GEM_OPEN.
 *
 * If flink/open is unsupported by this kernel driver, hardware-buffered DRI2
 * cannot work as designed and would need a different transport (e.g. dma-buf).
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

struct gem_flink_ {
    uint32_t handle;
    uint32_t name;
};

struct gem_open_ {
    uint32_t handle;
    uint32_t name;
};

struct via_gem_mmap {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};

#define IOWR(nr, t) _IOWR(DRM_IOCTL_BASE, nr, t)

int main(void)
{
    /* --- process A: allocate --- */
    int fda = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fda < 0) { printf("open A: %s\n", strerror(errno)); return 1; }

    struct via_gem_alloc a;
    memset(&a, 0, sizeof(a));
    a.alignment = 64;
    a.size = 4096 * 32;
    a.domain = 2; /* VRAM */

    if (ioctl(fda, IOWR(DRM_COMMAND_BASE + 0x20, struct via_gem_alloc), &a)) {
        printf("GEM_ALLOC failed: %s\n", strerror(errno));
        return 1;
    }
    printf("allocated handle=%u size=%llu\n", a.handle, (unsigned long long)a.size);

    /* --- flink it (DRM_IOCTL_GEM_FLINK = 0x0a) --- */
    struct gem_flink_ fl = { .handle = a.handle, .name = 0 };
    int r = ioctl(fda, IOWR(0x0a, struct gem_flink_), &fl);
    printf("GEM_FLINK: rc=%d %s", r, r ? strerror(errno) : "OK\n");
    if (r) { printf("  -> flink UNSUPPORTED: DRI2 name-sharing impossible\n"); return 2; }
    printf("  flink name=%u\n", fl.name);

    /* --- process B (separate fd, like a GL client) opens by name --- */
    int fdb = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fdb < 0) { printf("open B: %s\n", strerror(errno)); return 1; }

    struct gem_open_ go = { .handle = 0, .name = fl.name };
    r = ioctl(fdb, IOWR(0x0b, struct gem_open_), &go);
    printf("GEM_OPEN in fd B: rc=%d %s", r, r ? strerror(errno) : "OK\n");
    if (r) { printf("  -> cross-process open FAILED\n"); return 3; }
    printf("  local handle=%u (same BO as A's %u)\n", go.handle, a.handle);

    /* --- map in B and verify shared memory --- */
    struct via_gem_mmap m;
    memset(&m, 0, sizeof(m));
    m.handle = go.handle;
    r = ioctl(fdb, IOWR(DRM_COMMAND_BASE + 0x21, struct via_gem_mmap), &m);
    printf("GEM_MMAP(B): rc=%d %s", r, r ? strerror(errno) : "OK\n");
    if (r) return 4;

    void *pb = mmap(NULL, a.size, PROT_READ | PROT_WRITE, MAP_SHARED, fdb, m.offset);
    if (pb == MAP_FAILED) { printf("mmap B: %s\n", strerror(errno)); return 5; }

    struct via_gem_mmap ma;
    memset(&ma, 0, sizeof(ma));
    ma.handle = a.handle;
    ioctl(fda, IOWR(DRM_COMMAND_BASE + 0x21, struct via_gem_mmap), &ma);
    void *pa = mmap(NULL, a.size, PROT_READ | PROT_WRITE, MAP_SHARED, fda, ma.offset);
    if (pa == MAP_FAILED) { printf("mmap A: %s\n", strerror(errno)); return 6; }

    ((volatile uint32_t *)pa)[0] = 0xDEADBEEF;
    uint32_t seen = ((volatile uint32_t *)pb)[0];
    printf("write via A, read via B: 0x%08x %s\n", seen,
           seen == 0xDEADBEEF ? "SHARED-OK" : "not shared");

    munmap(pa, a.size); munmap(pb, a.size);
    close(fda); close(fdb);

    if (seen != 0xDEADBEEF) return 7;
    printf("\nGATE PASS: flink + cross-process open + shared mapping work.\n");
    return 0;
}
