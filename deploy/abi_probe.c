/* abi_probe <domain>
 *
 * Minimal check that GEM_ALLOC works for a given domain value.
 * Used by swap-module.sh to prove the patched kernel module no longer
 * oopses on the DDX's flag-style domain (4 = VRAM).
 *
 * Exit 0 = allocation succeeded, nonzero = failed.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <stdint.h>

#include <drm.h>

struct via_gem_alloc {
    uint32_t alignment, pad;
    uint64_t size;
    uint32_t domain, handle;
    uint64_t offset;
};

#define VIA_DRM_COMMAND_BASE 0x40
#define VIA_ALLOC DRM_IOWR(VIA_DRM_COMMAND_BASE + 0x20, struct via_gem_alloc)

int main(int argc, char **argv)
{
    unsigned long dom = (argc > 1) ? strtoul(argv[1], NULL, 0) : 4;

    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        printf("open /dev/dri/card0: %s\n", strerror(errno));
        return 1;
    }

    struct via_gem_alloc a;
    memset(&a, 0, sizeof(a));
    a.alignment = 64;
    a.size = 4096 * 16;
    a.domain = (uint32_t)dom;

    if (ioctl(fd, VIA_ALLOC, &a)) {
        printf("GEM_ALLOC domain=%lu FAILED: %s\n", dom, strerror(errno));
        close(fd);
        return 1;
    }

    printf("GEM_ALLOC domain=%lu OK handle=%u offset=0x%llx\n",
           dom, a.handle, (unsigned long long)a.offset);
    close(fd);
    return 0;
}
