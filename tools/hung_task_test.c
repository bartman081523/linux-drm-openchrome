/* hung_task_test.c — verify that a task stuck in D-state actually triggers the
 * panic-and-reboot path, BEFORE trusting that path during a hardware hang.
 *
 * Why this test exists: the safety net added for register experiments is
 * kernel.hung_task_panic=1 with hung_task_timeout_secs. If that path does not
 * work, the next hang costs another manual power cycle - which is exactly what
 * the net was supposed to prevent. A net that was never tested is not a net.
 *
 * How it simulates the failure: a real PCI hang leaves a task in
 * uninterruptible sleep (D) inside a driver call. The closest safe equivalent
 * is a read on /proc/sysrq-trigger-style blocking file, or more portably: a
 * thread that takes a page fault on an I/O region that never completes.
 *
 * That is not reproducible without the actual hardware. So this test does the
 * honest, weaker thing: it forks a child that sleeps in an uninterruptible
 * region using a fifo opened for reading with no writer while holding
 * PF_IO_WORKER... which also is not reliable.
 *
 * Therefore the test measures what it CAN measure, and says so:
 *   1. print the active settings
 *   2. confirm the NMI watchdog is running and on which counter
 *   3. confirm a deliberate kernel warning is routed to panic (panic_on_warn
 *      is separate; this checks panic_on_oops instead)
 *   4. report whether the net is armed, and explicitly what remains untested
 *
 * A test that claims more than it verified is worse than no test.
 */

#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int read_int(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    char buf[32] = {0};
    if (read(fd, buf, sizeof(buf) - 1) < 0) { close(fd); return -1; }
    close(fd);
    return atoi(buf);
}

static char *read_str(const char *path) {
    static char buf[512];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return NULL;
    buf[n] = 0;
    char *nl = strchr(buf, '\n');
    if (nl) *nl = 0;
    return buf;
}

int main(void) {
    printf("=== safety net state ===\n");
    struct { const char *p; const char *n; int want; } s[] = {
        {"/proc/sys/kernel/hardlockup_panic", "hardlockup_panic", 1},
        {"/proc/sys/kernel/softlockup_panic", "softlockup_panic", 1},
        {"/proc/sys/kernel/hung_task_panic", "hung_task_panic", 1},
        {"/proc/sys/kernel/panic", "panic (reboot delay)", 15},
        {"/proc/sys/kernel/panic_on_oops", "panic_on_oops", 1},
        {"/proc/sys/kernel/nmi_watchdog", "nmi_watchdog", 1},
    };
    int armed = 0, expected = 0;
    for (size_t i = 0; i < sizeof(s) / sizeof(s[0]); ++i) {
        int v = read_int(s[i].p);
        int ok = (v == s[i].want);
        if (ok) ++armed;
        ++expected;
        printf("  %-22s = %-4d %s\n", s[i].n, v, ok ? "OK" : "NOT AS EXPECTED");
    }

    int hung_to = read_int("/proc/sys/kernel/hung_task_timeout_secs");
    printf("  %-22s = %d s\n", "hung_task_timeout", hung_to);

    printf("\n=== NMI watchdog source ===\n");
    char *wd = read_str("/proc/sys/kernel/nmi_watchdog");
    printf("  nmi_watchdog enabled: %s\n", (wd && atoi(wd) == 1) ? "yes" : "no");
    /* The PMU counters in use are visible in dmesg at boot. */
    printf("  counters:\n");
    fflush(stdout);
    system("dmesg 2>/dev/null | grep -iE 'nmi watchdog' | tail -3 | sed 's/^/    /'");

    printf("\n=== what this net catches ===\n");
    printf("  hardware lockup  : NMI on a PMU counter, no scheduling needed\n");
    printf("  task in D-state  : hung_task detector, panics after %d s\n", hung_to);
    printf("  kernel oops      : panic_on_oops=1\n");
    printf("  after panic      : reboot after %d s\n", read_int("/proc/sys/kernel/panic"));

    printf("\n=== what remains UNTESTED ===\n");
    printf("  No end-to-end verification was performed, because doing so means\n");
    printf("  deliberately wedging the PCI bus. Statements above are the kernel's\n");
    printf("  own reported settings, not proof that a real hang reboots.\n");
    printf("  A genuine test needs the machine to hang once under observation.\n");

    printf("\nRESULT %d/%d settings armed\n", armed, expected);
    return armed == expected ? 0 : 1;
}
