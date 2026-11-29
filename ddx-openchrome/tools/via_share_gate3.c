/* CORRECTED (v3) buffer-sharing gate.
 *
 * Why the previous probes failed: struct drm_gem_open is
 *     { __u32 name; __u32 handle; __u64 size; }
 * but the probes used { handle, name, size } and assigned .name, which put
 * the flink name into the *handle* field. The kernel therefore looked up
 * name==0 and returned ENOENT. GEM is not broken - the probe was.
 *
 * Build: gcc -O0 -I/usr/include/libdrm -o via_share_gate3 via_share_gate3.c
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

#include <drm.h>

struct via_gem_alloc {
    uint32_t alignment, pad;
    uint64_t size;
    uint32_t domain, handle;
    uint64_t offset;
};
struct via_gem_mmap { uint32_t handle, pad; uint64_t offset; };

#define VIA_ALLOC DRM_IOWR(DRM_COMMAND_BASE + 0x20, struct via_gem_alloc)
#define VIA_MMAP  DRM_IOWR(DRM_COMMAND_BASE + 0x21, struct via_gem_mmap)

int main(void)
{
    int fds = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    int fdc = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fds < 0 || fdc < 0) { printf("open: %s\n", strerror(errno)); return 1; }

    printf("sizeof(drm_gem_open)=%zu (expected 16)\n", sizeof(struct drm_gem_open));

    struct via_gem_alloc a;
    memset(&a, 0, sizeof(a));
    a.alignment = 64;
    a.size = 4096 * 32;
    a.domain = 2;
    if (ioctl(fds, VIA_ALLOC, &a)) { printf("alloc: %s\n", strerror(errno)); return 1; }
    printf("server alloc handle=%u\n", a.handle);

    struct drm_gem_flink fl = { .handle = a.handle, .name = 0 };
    if (ioctl(fds, DRM_IOCTL_GEM_FLINK, &fl)) {
        printf("flink: %s\n", strerror(errno));
        return 1;
    }
    printf("flink name=%u\n", fl.name);

    /* --- the corrected call --- */
    struct drm_gem_open op;
    memset(&op, 0, sizeof(op));
    op.name = fl.name;              /* correct field now */
    if (ioctl(fdc, DRM_IOCTL_GEM_OPEN, &op)) {
        printf("GEM_OPEN(client fd): %s\n", strerror(errno));
        return 2;
    }
    printf("GEM_OPEN(client fd) OK -> handle=%u size=%llu\n",
           op.handle, (unsigned long long)op.size);

    /* prove the two handles alias the same VRAM */
    struct via_gem_mmap ms = { .handle = a.handle, .pad = 0, .offset = 0 };
    struct via_gem_mmap mc = { .handle = op.handle, .pad = 0, .offset = 0 };
    if (ioctl(fds, VIA_MMAP, &ms) || ioctl(fdc, VIA_MMAP, &mc)) {
        printf("mmap ioctl: %s\n", strerror(errno));
        return 3;
    }

    size_t sz = a.size;
    void *ps = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fds, ms.offset);
    void *pc = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fdc, mc.offset);
    if (ps == MAP_FAILED || pc == MAP_FAILED) {
        printf("mmap: %s\n", strerror(errno));
        return 4;
    }

    ((volatile uint32_t *)ps)[0] = 0xCAFEF00D;
    __sync_synchronize();
    uint32_t seen = ((volatile uint32_t *)pc)[0];
    printf("server wrote 0xCAFEF00D, client read 0x%08x -> %s\n",
           seen, seen == 0xCAFEF00D ? "ALIASED (shared)" : "NOT SHARED");

    munmap(ps, sz); munmap(pc, sz);
    close(fds); close(fdc);

    if (seen != 0xCAFEF00D) { printf("\nGATE FAIL\n"); return 5; }
    printf("\nGATE PASS: DRI2 name transport works. DDX DRI2 is implementable.\n");
    return 0;
}
