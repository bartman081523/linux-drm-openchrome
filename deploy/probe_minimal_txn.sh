#!/bin/bash
# probe_minimal_txn.sh - READ ONLY. Does the minimal set resolve by itself?
#
# WHAT THE LAST RUN ESTABLISHED
# =============================
#   openssl 4.1.0 provides libcrypto.so=4-64, libssl.so=4-64
#   the installed openssl 3.6.2 provides ...so=3-64
#   and THIS list still requires the =3 soname:
#     cryptsetup curl freerdp libarchive libngtcp2 libsasl openssh
#     openvpn ostree pacman sudo systemd
#
# So a "just openssl" upgrade would remove the shared library out from under
# pacman, sudo and systemd while they are running. That is not a risk to weigh;
# it is a guaranteed breakage. The set above has to move together, in one
# transaction, or not at all.
#
# THE OPEN QUESTION THIS ANSWERS
# ==============================
# Do the CURRENT repo builds of those packages need glibc 2.44 (which would pull
# glibc, and glibc pulls bash/coreutils/util-linux/...), or do they still run
# against the installed glibc 2.43? Measure, do not assume: the ELF version tags
# in the downloaded packages answer it exactly.
set -u

SET="openssl flashrom cryptsetup curl freerdp libarchive libngtcp2 libsasl openssh openvpn ostree pacman sudo systemd"

echo "############################################################"
echo "# 1. dry run of the minimal set, no -u"
echo "############################################################"
echo "packages requested: $SET"
echo
pacman -S --print --noconfirm $SET 2>&1 | head -60

echo
echo "############################################################"
echo "# 2. does that set resolve at all?"
echo "############################################################"
pacman -S --print --noconfirm $SET >/dev/null 2>/tmp/txn.err
if [ -s /tmp/txn.err ]; then
  echo "DOES NOT RESOLVE. pacman says:"
  head -25 /tmp/txn.err
else
  echo "RESOLVES CLEANLY - the set is self-consistent"
fi

echo
echo "############################################################"
echo "# 3. how many packages would actually move?"
echo "############################################################"
n=$(pacman -S --print --noconfirm $SET 2>/dev/null | grep -c '^/')
echo "total packages in transaction: $n"

echo
echo "############################################################"
echo "# 4. do the repo builds need a newer glibc than installed?"
echo "############################################################"
echo "installed glibc provides up to: $(strings /usr/lib/libc.so.6 | grep -oE '^GLIBC_2\.[0-9]+$' | sort -V | tail -1)"
echo
echo "--- download each package to /tmp and read its ELF version requirements ---"
mkdir -p /tmp/txncheck
cd /tmp/txncheck || exit 1
echo penaten86 | sudo -S -p '' pacman -Sw --noconfirm --cachedir /tmp/txncheck $SET >/tmp/dl.log 2>&1
tail -3 /tmp/dl.log
echo
worst=""
for f in /tmp/txncheck/*.pkg.tar.zst; do
  [ -f "$f" ] || continue
  base=$(basename "$f" .pkg.tar.zst)
  # extract only the ELF binaries, then read their GLIBC_ version needs
  maxv=$(tar --zstd -xOf "$f" usr/bin/pacman usr/bin/sudo usr/bin/flashrom \
            usr/bin/openssl usr/bin/curl usr/lib/systemd/systemd 2>/dev/null \
         | strings 2>/dev/null | grep -oE 'GLIBC_2\.[0-9]+' | sort -V | tail -1)
  printf '%-46s %s\n' "${base:0:46}" "${maxv:-–}"
  [ -n "$maxv" ] && worst="$maxv"
done

echo
echo "############################################################"
echo "# 5. space after downloading them"
echo "############################################################"
df -h / | tail -1
du -sh /tmp/txncheck

echo
echo "############################################################"
echo "# 6. what is left over that still needs libcrypto.so=3?"
echo "############################################################"
echo "--- every installed package declaring the OLD soname as a dependency ---"
for p in $(pacman -Qq 2>/dev/null); do
  d=$(pacman -Qi "$p" 2>/dev/null | sed -n 's/^Depends On *: //p')
  case "$d" in
    *libcrypto.so=3*|*libssl.so=3*) echo "  $p" ;;
  esac
done | head -30

echo
echo "############################################################"
echo "# Nothing installed. This measured the transaction."
echo "############################################################"
