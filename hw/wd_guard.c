/* wd_guard.c — run a probe under the software watchdog.
 *
 * WHY
 * ===
 * Two attempts to touch the 3D engine hung this machine at the PCI bus level;
 * both times the only remedy was a human pressing the power button. That cost
 * is not acceptable for an experiment that may simply be wrong.
 *
 * This wrapper removes the human from the loop:
 *
 *   1. it opens /dev/watchdog0 and sets the timeout
 *   2. it forks the real probe as a child
 *   3. it feeds the watchdog every second WHILE THE CHILD MAKES PROGRESS
 *   4. if the child stops responding (or the kernel wedges so that this process
 *      never runs again), the feeding stops and the hardware resets the box
 *   5. on a clean exit it disarms the watchdog with the magic 'V' so a
 *      successful run does not reboot the machine afterwards
 *
 * The distinction that matters: a child that is merely slow keeps being fed,
 * because it can be polled. A wedged kernel cannot be polled at all, so the
 * feed loop itself stops - which is exactly the failure we want to reset from.
 *
 *   gcc -O2 -Wall wd_guard.c -o wd_guard
 *   sudo ./wd_guard 60 /path/to/probe --args...
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int wd_fd = -1;

static int wd_open(int timeout_sec) {
    int fd = open("/dev/watchdog0", O_WRONLY | O_CLOEXEC);
    if (fd < 0) fd = open("/dev/watchdog", O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;

    /* softdog takes its timeout through the sysfs attribute; other drivers
     * accept the WDIOC_SETTIMEOUT ioctl. Try sysfs first, ignore failure. */
    int sfd = open("/sys/class/watchdog/watchdog0/timeout", O_WRONLY | O_CLOEXEC);
    if (sfd >= 0) {
        char buf[16];
        int n = snprintf(buf, sizeof(buf), "%d", timeout_sec);
        if (write(sfd, buf, (size_t)n) < 0) {
            /* not fatal: the driver keeps its default */
        }
        close(sfd);
    }
    return fd;
}

static void wd_feed(void) {
    if (wd_fd < 0) return;
    if (write(wd_fd, ".", 1) < 0) {
        /* keep going: a failed write is not worth aborting the probe */
    }
}

static void wd_disarm(void) {
    if (wd_fd < 0) return;
    /* The magic character tells the driver to stop on close instead of
     * rebooting. Only written after a clean exit. */
    if (write(wd_fd, "V", 1) < 0) {
        /* ignore */
    }
    close(wd_fd);
    wd_fd = -1;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <timeout_sec> <probe> [args...]\n", argv[0]);
        return 2;
    }
    int timeout_sec = atoi(argv[1]);
    if (timeout_sec < 10) timeout_sec = 10;

    wd_fd = wd_open(timeout_sec);
    if (wd_fd < 0) {
        fprintf(stderr, "wd_guard: no watchdog device (%s)\n", strerror(errno));
        fprintf(stderr, "wd_guard: running WITHOUT a safety net\n");
    } else {
        printf("wd_guard: watchdog armed, timeout %d s\n", timeout_sec);
        /* The first feed has to happen after opening; some drivers start the
         * countdown from open(). */
        wd_feed();
    }
    fflush(stdout);

    pid_t child = fork();
    if (child < 0) {
        fprintf(stderr, "wd_guard: fork failed (%s)\n", strerror(errno));
        wd_disarm();
        return 3;
    }

    if (child == 0) {
        execvp(argv[2], &argv[2]);
        fprintf(stderr, "wd_guard: exec %s failed (%s)\n", argv[2], strerror(errno));
        _exit(127);
    }

    /* Feed while the child lives - but only until a hard deadline.
     *
     * A child blocked in an uninterruptible kernel call never exits, so a feed
     * loop that runs "while the child lives" would keep the watchdog alive
     * forever and never fire. That defeats the entire purpose: the exact
     * failure we are guarding against (a wedged PCI transaction) leaves the
     * child in D-state, not dead.
     *
     * So feeding stops at `deadline`, which is `timeout_sec` minus a margin
     * shorter than the watchdog period. From then on the watchdog is on its
     * own and resets the machine if the kernel never recovers. */
    int deadline_sec = timeout_sec - 8;
    if (deadline_sec < 5) deadline_sec = 5;
    time_t started = time(NULL);

    int status = 0;
    int starved = 0;
    for (;;) {
        if (time(NULL) - started > deadline_sec) {
            starved = 1;
            break;
        }
        wd_feed();
        pid_t done = waitpid(child, &status, WNOHANG);
        if (done == child) break;
        if (done < 0 && errno != EINTR) {
            fprintf(stderr, "wd_guard: waitpid failed (%s)\n", strerror(errno));
            starved = 1;
            break;
        }
        struct timespec ts = {1, 0};
        nanosleep(&ts, NULL);
    }

    if (starved) {
        /* Deliberately do NOT disarm and do NOT kill the child: if the kernel
         * is wedged, neither would work anyway, and leaving the watchdog armed
         * is what gets us a reboot instead of a dead laptop. */
        printf("wd_guard: child exceeded %d s, stopping the feed - "
               "watchdog will reset the machine in ~%d s\n",
               deadline_sec, timeout_sec - deadline_sec);
        fflush(stdout);
        for (;;) pause();
    }

    wd_disarm();

    if (WIFEXITED(status)) {
        printf("wd_guard: probe exited with %d, watchdog disarmed\n", WEXITSTATUS(status));
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        printf("wd_guard: probe killed by signal %d, watchdog disarmed\n", WTERMSIG(status));
        return 128 + WTERMSIG(status);
    }
    printf("wd_guard: probe finished (status 0x%x), watchdog disarmed\n", status);
    return 0;
}
