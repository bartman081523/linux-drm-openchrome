/* Is GEM_FLINK real, or a stub?
 *
 * Real flink inserts the object into dev->object_name_idr, so two DIFFERENT
 * objects in the SAME process must receive two DIFFERENT names (typically 1
 * and 2). If both come back with the same name, no entry was actually
 * inserted and GEM_OPEN can only ever return ENOENT.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <stdint.h>

#define IOWR(nr, t) _IOWR('d', nr, t)

struct via_gem_alloc {
    uint32_t alignment, pad;
    uint64_t size;
    uint32_t domain, handle;
    uint64_t offset;
};
struct gem_flink { uint32_t handle, name; };

static int alloc(int fd, uint32_t size, uint32_t *h)
{
    struct via_gem_alloc a;
    memset(&a, 0, sizeof(a));
    a.alignment = 64; a.size = size; a.domain = 2;
    if (ioctl(fd, IOWR(0x40 + 0x20, struct via_gem_alloc), &a)) return -1;
    *h = a.handle;
    return 0;
}

int main(void)
{
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { printf("open: %s\n", strerror(errno)); return 1; }

    uint32_t h1, h2, h3;
    if (alloc(fd, 4096 * 8, &h1) || alloc(fd, 4096 * 16, &h2) ||
        alloc(fd, 4096 * 24, &h3)) {
        printf("alloc failed: %s\n", strerror(errno));
        return 1;
    }
    printf("handles: %u %u %u\n", h1, h2, h3);

    struct gem_flink f1 = { h1, 0 }, f2 = { h2, 0 }, f3 = { h3, 0 };
    int r1 = ioctl(fd, IOWR(0x0a, struct gem_flink), &f1);
    int r2 = ioctl(fd, IOWR(0x0a, struct gem_flink), &f2);
    int r3 = ioctl(fd, IOWR(0x0a, struct gem_flink), &f3);

    printf("flink h%u -> rc=%d name=%u\n", h1, r1, f1.name);
    printf("flink h%u -> rc=%d name=%u\n", h2, r2, f2.name);
    printf("flink h%u -> rc=%d name=%u\n", h3, r3, f3.name);

    int distinct = (f1.name != f2.name) && (f2.name != f3.name) &&
                   (f1.name != f3.name) && f1.name && f2.name && f3.name;

    printf("\n%s\n", distinct
        ? "FLINK IS REAL - names are distinct and persistent."
        : "FLINK IS A STUB - different objects share one name, nothing is stored.");

    if (!distinct)
        printf("=> GEM_OPEN can never succeed; DRI2 name transport is dead.\n");

    /* double-check: re-flink h1 must return the SAME cached name */
    struct gem_flink again = { h1, 0 };
    ioctl(fd, IOWR(0x0a, struct gem_flink), &again);
    printf("re-flink h%u -> name=%u (expected %u, %s)\n", h1, again.name, f1.name,
           again.name == f1.name ? "cached OK" : "MISMATCH");

    close(fd);
    return distinct ? 0 : 2;
}
