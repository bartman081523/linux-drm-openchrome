// via_wdt.c — VIA chipset watchdog, ported to Linux 6.8 and extended to the
// VT8237A southbridge (PCI 1106:3337) found on this machine.
//
// ORIGIN
// ======
// Derived from drivers/watchdog/via_wdt.c (Marc Vertes, Sigfox, GPL-2.0),
// originally supporting CX700 / VX800 / VX855. Those are northbridge-
// integrated chipsets. The VT8237A here is a separate southbridge, which is
// why the stock module loads and registers nothing: its id_table does not
// match, so probe() is never called.
//
// WHY THE PORT EXISTS
// ===================
// Two attempts to exercise the 3D engine hung this machine at the PCI level,
// leaving the kernel in an uninterruptible state where softdog cannot help -
// its timer needs the scheduler, which is exactly what stops running. A
// chipset watchdog is independent of the CPU and would reset the box.
//
// WHAT IS KNOWN BEFORE TESTING
// ============================
// The driver needs two PCI configuration registers in the device:
//   0xE8  MMIO base address (dword)
//   0xEC  watchdog enable/MMIO-enable bits (byte)
// Read on the VT8237A before writing any code:
//   0xE8 = 0x00000000
//   0xEC = 0x00
// Both read as zero, which per the probe logic below means "MMIO setting
// failed" and a clean -ENODEV. So the expected outcome of loading this module
// is a clean refusal, not a working watchdog.
//
// That expectation is written down here on purpose: if the module instead
// probes successfully, the registers are hidden behind a BIOS/PnP setting and
// the watchdog is reachable after all. Either result is informative, and
// neither hangs the machine, because probe touches no engine state - it only
// writes those two configuration registers.
//
// PORTING NOTES (3.10 -> 6.8)
// ===========================
//   DEFINE_TIMER(timer, fn, 0, 0)      -> timer_setup()
//   fn(unsigned long data)             -> fn(struct timer_list *)
//   DEFINE_PCI_DEVICE_TABLE(x)         -> const struct pci_device_id x[]
//   PCI_DEVICE_ID_VIA_*                -> local defines (not exported any more)
//
// Build: make -C /lib/modules/$(uname -r)/build M=$PWD modules

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/device.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/timer.h>
#include <linux/watchdog.h>

/* Configuration registers relative to the PCI device */
#define VIA_WDT_MMIO_BASE 0xe8 /* MMIO region base address */
#define VIA_WDT_CONF 0xec      /* watchdog enable state */

/* Bits for the VIA_WDT_CONF register */
#define VIA_WDT_CONF_ENABLE 0x01 /* 1: enable watchdog */
#define VIA_WDT_CONF_MMIO 0x02   /* 1: enable watchdog MMIO */

/* The MMIO region holds the control register and the hardware counter. */
#define VIA_WDT_MMIO_LEN 8 /* MMIO region length in bytes */
#define VIA_WDT_CTL 0      /* MMIO addr+0: state/control register */
#define VIA_WDT_COUNT 4    /* MMIO addr+4: timer counter register */

/* Bits for the control register */
#define VIA_WDT_RUNNING 0x01  /* 0: stop, 1: running */
#define VIA_WDT_FIRED 0x02    /* 1: restarted by an expired watchdog */
#define VIA_WDT_PWROFF 0x04   /* 0: reset, 1: power off */
#define VIA_WDT_DISABLED 0x08 /* 1: timer disabled */
#define VIA_WDT_TRIGGER 0x80  /* 1: start a new countdown */

#define WDT_HW_HEARTBEAT 1
#define WDT_HEARTBEAT (HZ / 2)
#define WDT_TIMEOUT_MAX 1023
#define WDT_TIMEOUT 60

static int timeout = WDT_TIMEOUT;
module_param(timeout, int, 0);
MODULE_PARM_DESC(timeout, "Watchdog timeout in seconds, 1..1023 (default 60)");

static bool nowayout = WATCHDOG_NOWAYOUT;
module_param(nowayout, bool, 0);
MODULE_PARM_DESC(nowayout, "Watchdog cannot be stopped once started");

static struct watchdog_device wdt_dev;
static struct resource wdt_res;
static void __iomem *wdt_mem;
static unsigned int mmio;
static struct timer_list wdt_timer;
static unsigned long next_heartbeat;

static inline void wdt_reset_hw(void) {
    unsigned int ctl = readl(wdt_mem);
    writel(ctl | VIA_WDT_TRIGGER, wdt_mem);
}

/*
 * The timer keeps the hardware pinging as long as userspace is alive.
 * Condition 1: someone has /dev/watchdog open and the next heartbeat is still
 *              in the future - keep feeding the chip.
 * Condition 2: userspace stopped the watchdog - keep feeding so it does not
 *              fire by itself.
 * Otherwise stop feeding and let the hardware count down.
 */
static void wdt_timer_tick(struct timer_list *t) {
    (void)t;
    if (time_before(jiffies, next_heartbeat) || (!watchdog_active(&wdt_dev))) {
        wdt_reset_hw();
        mod_timer(&wdt_timer, jiffies + WDT_HEARTBEAT);
    } else {
        pr_crit("I will reboot your machine!\n");
    }
}

static int wdt_ping(struct watchdog_device *wdd) {
    next_heartbeat = jiffies + wdd->timeout * HZ;
    return 0;
}

static int wdt_start(struct watchdog_device *wdd) {
    unsigned int ctl = readl(wdt_mem);

    writel(wdd->timeout, wdt_mem + VIA_WDT_COUNT);
    writel(ctl | VIA_WDT_RUNNING | VIA_WDT_TRIGGER, wdt_mem);
    wdt_ping(wdd);
    mod_timer(&wdt_timer, jiffies + WDT_HEARTBEAT);
    return 0;
}

static int wdt_stop(struct watchdog_device *wdd) {
    unsigned int ctl = readl(wdt_mem);
    (void)wdd;

    writel(ctl & ~VIA_WDT_RUNNING, wdt_mem);
    return 0;
}

static int wdt_set_timeout(struct watchdog_device *wdd, unsigned int new_timeout) {
    writel(new_timeout, wdt_mem + VIA_WDT_COUNT);
    wdd->timeout = new_timeout;
    return 0;
}

static const struct watchdog_info wdt_info = {
    .identity = "VIA watchdog",
    .options = WDIOF_CARDRESET | WDIOF_SETTIMEOUT | WDIOF_MAGICCLOSE | WDIOF_KEEPALIVEPING,
};

static const struct watchdog_ops wdt_ops = {
    .owner = THIS_MODULE,
    .start = wdt_start,
    .stop = wdt_stop,
    .ping = wdt_ping,
    .set_timeout = wdt_set_timeout,
};

static struct watchdog_device wdt_dev = {
    .info = &wdt_info,
    .ops = &wdt_ops,
    .min_timeout = 1,
    .max_timeout = WDT_TIMEOUT_MAX,
};

static int wdt_probe(struct pci_dev *pdev, const struct pci_device_id *ent) {
    unsigned char conf;
    int ret = -ENODEV;
    (void)ent;

    dev_info(&pdev->dev, "probing VIA watchdog on %04x:%04x\n",
             pdev->vendor, pdev->device);

    if (pci_enable_device(pdev)) {
        dev_err(&pdev->dev, "cannot enable PCI device\n");
        return -ENODEV;
    }

    /*
     * Ask for an unused page-aligned MMIO slot in the high MMIO range that
     * VIA northbridges use for this block. On a device where the watchdog
     * block does not exist the following config write is a no-op and the
     * readback below returns zero, so probe fails cleanly.
     */
    if (allocate_resource(&iomem_resource, &wdt_res, VIA_WDT_MMIO_LEN,
                          0xf0000000, 0xffffff00, 0xff, NULL, NULL)) {
        dev_err(&pdev->dev, "MMIO allocation failed\n");
        goto err_out_disable_device;
    }

    pci_write_config_dword(pdev, VIA_WDT_MMIO_BASE, wdt_res.start);
    pci_read_config_byte(pdev, VIA_WDT_CONF, &conf);
    conf |= VIA_WDT_CONF_ENABLE | VIA_WDT_CONF_MMIO;
    pci_write_config_byte(pdev, VIA_WDT_CONF, conf);

    pci_read_config_dword(pdev, VIA_WDT_MMIO_BASE, &mmio);
    if (!mmio) {
        dev_err(&pdev->dev,
                "MMIO setting failed (0x%02x reads 0). This device does not "
                "expose the VIA watchdog block; check BIOS PnP settings.\n",
                VIA_WDT_MMIO_BASE);
        goto err_out_resource;
    }
    dev_info(&pdev->dev, "VIA chipset watchdog MMIO at %x\n", mmio);

    if (!request_mem_region(mmio, VIA_WDT_MMIO_LEN, "via_wdt")) {
        dev_err(&pdev->dev, "MMIO region busy\n");
        goto err_out_resource;
    }

    wdt_mem = ioremap(mmio, VIA_WDT_MMIO_LEN);
    if (!wdt_mem) {
        dev_err(&pdev->dev, "cannot remap watchdog registers\n");
        goto err_out_release;
    }

    if (timeout < 1 || timeout > WDT_TIMEOUT_MAX)
        timeout = WDT_TIMEOUT;

    wdt_dev.timeout = timeout;
    watchdog_set_nowayout(&wdt_dev, nowayout);
    if (readl(wdt_mem) & VIA_WDT_FIRED)
        wdt_dev.bootstatus |= WDIOF_CARDRESET;

    ret = watchdog_register_device(&wdt_dev);
    if (ret)
        goto err_out_iounmap;

    /* Start pinging in case the BIOS already enabled the watchdog. */
    mod_timer(&wdt_timer, jiffies + WDT_HEARTBEAT);
    dev_info(&pdev->dev, "VIA watchdog registered, timeout %u s\n", timeout);
    return 0;

err_out_iounmap:
    iounmap(wdt_mem);
    wdt_mem = NULL;
err_out_release:
    release_mem_region(mmio, VIA_WDT_MMIO_LEN);
err_out_resource:
    release_resource(&wdt_res);
err_out_disable_device:
    pci_disable_device(pdev);
    return ret;
}

static void wdt_remove(struct pci_dev *pdev) {
    watchdog_unregister_device(&wdt_dev);
    del_timer_sync(&wdt_timer);
    iounmap(wdt_mem);
    wdt_mem = NULL;
    release_mem_region(mmio, VIA_WDT_MMIO_LEN);
    release_resource(&wdt_res);
    pci_disable_device(pdev);
}

/*
 * 1106:3337 = VT8237A PCI-to-ISA bridge, the southbridge on this machine.
 *
 * The original table listed only northbridge-integrated parts (CX700, VX800,
 * VX855). Adding the southbridge is the entire point of this file: without it
 * probe() is never reached and the module registers no watchdog even when the
 * hardware would support one.
 */
static const struct pci_device_id wdt_pci_table[] = {
    { PCI_DEVICE(PCI_VENDOR_ID_VIA, 0x8324) }, /* CX700  */
    { PCI_DEVICE(PCI_VENDOR_ID_VIA, 0x8353) }, /* VX800  */
    { PCI_DEVICE(PCI_VENDOR_ID_VIA, 0x8409) }, /* VX855  */
    { PCI_DEVICE(PCI_VENDOR_ID_VIA, 0x3337) }, /* VT8237A (this machine) */
    { 0 }
};
MODULE_DEVICE_TABLE(pci, wdt_pci_table);

static struct pci_driver wdt_driver = {
    .name = "via_wdt",
    .id_table = wdt_pci_table,
    .probe = wdt_probe,
    .remove = wdt_remove,
};

static int __init via_wdt_init(void) {
    timer_setup(&wdt_timer, wdt_timer_tick, 0);
    return pci_register_driver(&wdt_driver);
}

static void __exit via_wdt_exit(void) {
    pci_unregister_driver(&wdt_driver);
    del_timer_sync(&wdt_timer);
}

module_init(via_wdt_init);
module_exit(via_wdt_exit);

MODULE_AUTHOR("Marc Vertes <marc.vertes@sigfox.com>");
MODULE_AUTHOR("port to 6.8 + VT8237A: local");
MODULE_DESCRIPTION("Driver for watchdog timer on VIA chipset");
MODULE_LICENSE("GPL");
