/* Systematic buffer-sharing gate probe.
 *
 * DRI2's classic path needs GEM flink name -> GEM open in the client process.
 * Newer DRI2 can also carry dma-buf fds (prime). This probe maps out which
 * transports this (incomplete) kernel driver actually supports, so the DDX
 * work can target the transport that exists instead of the one we assume.
 *
 * Tests, in order:
 *   A. flink stability (same handle, twice)
 *   B. GEM_OPEN on the same fd
 *   C. GEM_OPEN on a second fd (the real DRI2 client case)
 *   D. PRIME handle -> dma-buf fd
 *   E. PRIME dma-buf fd -> handle (second fd)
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

#define DRM_IOCTL_BASE    'd'
#define DRM_COMMAND_BASE  0x40

struct via_gem_alloc {
    uint32_t alignment;
    uint32_t pad;
    uint64_t size;
    uint32_t domain;
    uint32_t handle;
    uint64_t offset;
};

struct gem_name_ {           /* drm_gem_flink / drm_gem_open share layout */
    uint32_t handle;
    uint32_t name;
};

struct prime_handle_ {       /* struct drm_prime_handle */
    uint32_t handle;
    uint32_t flags;
    int32_t  fd;
    uint32_t pad;            /* reserved in some versions */
};

#define IOWR(nr, t) _IOWR(DRM_IOCTL_BASE, nr, t)

static int alloc_bo(int fd, uint32_t size, uint32_t *handle, uint64_t *offset)
{
    struct via_gem_alloc a;
    memset(&a, 0, sizeof(a));
    a.alignment = 64;
    a.size = size;
    a.domain = 2; /* VRAM */
    if (ioctl(fd, IOWR(DRM_COMMAND_BASE + 0x20, struct via_gem_alloc), &a))
        return -1;
    *handle = a.handle;
    if (offset) *offset = a.offset;
    return 0;
}

int main(void)
{
    int fda = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    int fdb = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fda < 0 || fdb < 0) { printf("open failed: %s\n", strerror(errno)); return 1; }

    uint32_t h = 0; uint64_t off = 0;
    if (alloc_bo(fda, 4096 * 32, &h, &off)) { printf("alloc failed\n"); return 1; }
    printf("alloc handle=%u offset=0x%llx\n", h, (unsigned long long)off);

    /* ---- A: flink twice, check stability ---- */
    struct gem_name_ f1 = { h, 0 }, f2 = { h, 0 };
    int ra = ioctl(fda, IOWR(0x0a, struct gem_name_), &f1);
    int rb = ioctl(fda, IOWR(0x0a, struct gem_name_), &f2);
    printf("A flink#1 rc=%d name=%u | flink#2 rc=%d name=%u -> %s\n",
           ra, f1.name, rb, f2.name,
           (ra == 0 && rb == 0 && f1.name == f2.name && f1.name != 0)
               ? "STABLE (name is real)" : "INCONSISTENT");

    /* ---- B: open on same fd ---- */
    struct gem_name_ o1 = { 0, f1.name };
    int ro = ioctl(fda, IOWR(0x0b, struct gem_name_), &o1);
    printf("B open(same fd) rc=%d %s handle=%u\n", ro,
           ro ? strerror(errno) : "OK", o1.handle);

    /* ---- C: open on second fd (real client case) ---- */
    struct gem_name_ o2 = { 0, f1.name };
    int rc2 = ioctl(fdb, IOWR(0x0b, struct gem_name_), &o2);
    printf("C open(2nd fd)  rc=%d %s handle=%u\n", rc2,
           rc2 ? strerror(errno) : "OK", o2.handle);

    /* ---- D: PRIME handle -> fd ---- */
    struct prime_handle_ p = { h, 0, -1, 0 };
    int rd = ioctl(fda, IOWR(0x2d, struct prime_handle_), &p);
    printf("D PRIME handle->fd rc=%d %s fd=%d\n", rd,
           rd ? strerror(errno) : "OK", rd ? -1 : p.fd);

    /* ---- E: PRIME fd -> handle in second fd ---- */
    if (rd == 0 && p.fd >= 0) {
        struct prime_handle_ q = { 0, 0, p.fd, 0 };
        int re = ioctl(fdb, IOWR(0x2e, struct prime_handle_), &q);
        printf("E PRIME fd->handle rc=%d %s handle=%u\n", re,
               re ? strerror(errno) : "OK", q.handle);
        close(p.fd);
    }

    printf("\n--- verdict ---\n");
    int name_path  = (ra == 0 && rb == 0) && (ro == 0 || rc2 == 0);
    int prime_path = (rd == 0);
    printf("flink-name transport : %s\n", name_path ? "USABLE" : "BROKEN");
    printf("dma-buf/PRIME transport : %s\n", prime_path ? "USABLE" : "BROKEN");
    if (!name_path && !prime_path)
        printf("=> No cross-process buffer sharing. DRI2 needs a kernel fix.\n");
    else if (!name_path)
        printf("=> DRI2 must carry dma-buf fds; classic name path unusable.\n");

    close(fda); close(fdb);
    return 0;
}
