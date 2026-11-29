/* Positive control for ioctl numbering + the failing GEM_OPEN.
 *
 * If GEM_CLOSE succeeds, our struct layout and ioctl numbers are correct,
 * so a failing GEM_OPEN is a real kernel defect and not a probe bug.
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

struct gem_name { uint32_t handle, name; };

int main(void)
{
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { printf("open: %s\n", strerror(errno)); return 1; }

    /* two objects: one for close test, one for open test */
    struct via_gem_alloc a, b;
    uint32_t extra[2] = {3, 4};
    const char *labels[2] = {"close-test", "open-test"};
    struct via_gem_alloc *objs[2] = {&a, &b};

    for (int i = 0; i < 2; i++) {
        memset(objs[i], 0, sizeof(*objs[i]));
        objs[i]->alignment = 64;
        objs[i]->size = 4096u * extra[i];
        objs[i]->domain = 2;
        if (ioctl(fd, IOWR(0x40 + 0x20, struct via_gem_alloc), objs[i])) {
            printf("[%s] alloc failed: %s\n", labels[i], strerror(errno));
            return 1;
        }
    }
    printf("alloc: A handle=%u  B handle=%u\n", a.handle, b.handle);

    /* --- positive control: GEM_CLOSE (0x09) on A --- */
    struct gem_name c = { a.handle, 0 };
    int rc = ioctl(fd, IOWR(0x09, struct gem_name), &c);
    printf("GEM_CLOSE(0x09) handle=%u -> rc=%d %s  [numbering control]\n",
           a.handle, rc, rc ? strerror(errno) : "OK");

    /* --- flink B and try open with explicit name echo --- */
    struct gem_name f = { b.handle, 0 };
    rc = ioctl(fd, IOWR(0x0a, struct gem_name), &f);
    printf("GEM_FLINK(0x0a) handle=%u -> rc=%d name=%u %s\n",
           b.handle, rc, f.name, rc ? strerror(errno) : "");

    if (!rc) {
        struct gem_name o = { 0, f.name };
        rc = ioctl(fd, IOWR(0x0b, struct gem_name), &o);
        printf("GEM_OPEN (0x0b) name=%u  -> rc=%d %s handle=%u\n",
               f.name, rc, rc ? strerror(errno) : "OK", o.handle);
    }

    close(fd);
    return 0;
}
