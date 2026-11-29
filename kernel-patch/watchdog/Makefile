# Out-of-tree VIA watchdog module, ported to the running kernel.
#
# Build:  make -C /lib/modules/$(uname -r)/build M=$PWD modules
#
# The module is a superset of the in-tree via_wdt: it adds the VT8237A
# southbridge (1106:3337) to the id table so probe() is actually reached.
# Loading it on a device without the watchdog block fails cleanly with a
# message instead of hanging, because probe only touches two PCI config bytes.

obj-m := via_wdt.o
