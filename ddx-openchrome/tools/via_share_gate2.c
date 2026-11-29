/* CORRECTED cross-process sharing gate.
 *
 * Earlier probe used an 8-byte struct for GEM_OPEN. The real layout is
 * 16 bytes (handle, name, size), which changes the encoded ioctl number
 * and produced a bogus failure. This test uses the exact libdrm layouts.
 *
 * If this passes, the classic DRI2 name transport is viable and the DDX
 * can implement DRI2 buffers with GEM flink names.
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

#define IOWR(nr, t) _IOWR('d', nr, t)

struct via_gem_alloc {
    uint32_t alignment, pad;
    uint64_t size;
    uint32_t domain, handle;
    uint64_t offset;
};

/* exact libdrm layouts */
struct gem_flink { uint32_t handle, name; };                 /* 8  */
struct gem_open  { uint32_t handle, name; uint64_t size; };  /* 16 */
struct gem_close { uint32_t handle, pad; };                  /* 8  */
struct via_gem_mmap { uint32_t handle, pad; uint64_t offset; };

int main(void)
{
    int fds = open("/dev/dri/card0", O_RDWR | O_CLOEXEC); /* "server" */
    int fdc = open("/dev/dri/card0", O_RDWR | O_CLOEXEC); /* "client" */
    if (fds < 0 || fdc < 0) { printf("open: %s\n", strerror(errno)); return 1; }

    struct via_gem_alloc a;
    memset(&a, 0, sizeof(a));
    a.alignment = 64;
    a.size = 4096 * 32;
    a.domain = 2;
    if (ioctl(fds, IOWR(0x40 + 0x20, struct via_gem_alloc), &a)) {
        printf("ALLOC failed: %s\n", strerror(errno));
        return 1;
    }
    printf("server alloc: handle=%u size=%llu\n", a.handle,
           (unsigned long long)a.size);

    struct gem_flink f = { a.handle, 0 };
    if (ioctl(fds, IOWR(0x0a, struct gem_flink), &f)) {
        printf("FLINK failed: %s\n", strerror(errno));
        return 1;
    }
    printf("flink name=%u\n", f.name);

    /* THE decisive call, with the correct 16-byte struct */
    struct gem_open o;
    memset(&o, 0, sizeof(o));
    o.name = f.name;
    int r = ioctl(fdc, IOWR(0x0b, struct gem_open), &o);
    printf("GEM_OPEN(16B) in client fd -> rc=%d %s\n", r, r ? strerror(errno) : "OK");
    if (r) {
        printf("\nGATE FAIL: no cross-process buffer sharing.\n");
        return 2;
    }
    printf("client handle=%u reported size=%llu\n", o.handle,
           (unsigned long long)o.size);

    /* map both sides and prove they alias the same memory */
    struct via_gem_mmap ms, mc;
    memset(&ms, 0, sizeof(ms)); ms.handle = a.handle;
    memset(&mc, 0, sizeof(mc)); mc.handle = o.handle;
    if (ioctl(fds, IOWR(0x40 + 0x21, struct via_gem_mmap), &ms) ||
        ioctl(fdc, IOWR(0x40 + 0x21, struct via_gem_mmap), &mc)) {
        printf("MMAP ioctl failed: %s\n", strerror(errno));
        return 3;
    }

    void *ps = mmap(NULL, a.size, PROT_READ | PROT_WRITE, MAP_SHARED, fds, ms.offset);
    void *pc = mmap(NULL, a.size, PROT_READ | PROT_WRITE, MAP_SHARED, fdc, mc.offset);
    if (ps == MAP_FAILED || pc == MAP_FAILED) {
        printf("mmap failed: %s\n", strerror(errno));
        return 4;
    }

    ((volatile uint32_t *)ps)[0] = 0xCAFEF00D;
    __sync_synchronize();
    uint32_t seen = ((volatile uint32_t *)pc)[0];
    printf("server wrote 0xCAFEF00D, client read 0x%08x -> %s\n", seen,
           seen == 0xCAFEF00D ? "SHARED" : "NOT SHARED");

    munmap(ps, a.size);
    munmap(pc, a.size);
    close(fds);
    close(fdc);

    if (seen != 0xCAFEF00D) { printf("\nGATE FAIL: aliasing broken.\n"); return 5; }
    printf("\nGATE PASS: GEM flink name transport works.\n");
    printf("=> DRI2 buffers can be shared by name. Proceed with DDX DRI2.\n");
    return 0;
}
