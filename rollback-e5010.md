# OpenChrome / e5010 – Rollback-Notiz (2026-11-29)

## Ziel
Systemweite Umstellung auf den selbstgebauten Chrome9-Gallium-Stack.

## Befund (empirisch)
- `via_dri.so` + `/opt/mesa-openchrome/lib` liefern echte HW-Beschleunigung, aber nur
  über EGL/GBM (verifiziert: Gallium 0.4 on via, P4M900, Mesa 10.5.0-devel).
- Ein systemweiter `ldconfig`-Override bricht Xorg 21 / Mesa 26:
  `libglx.so` und `libdril_dri.so` banden gegen alte `libglapi.so.0` / `libgbm.so.1`
  -> SIGSEGV in der GLX-Initialisierung, LightDM-Respawn-Schleife (Zähler 510),
  SSH-Timeouts durch CPU-Last.
- `openchrome_drv.so` (DDX) hat kein DRI2 und meldet unter `via.modeset=1`:
  "Hardware acceleration is disabled" -> X11-Apps bleiben auf llvmpipe.

## Angewandte Änderungen
1. `/etc/ld.so.conf.d/00-mesa-openchrome.conf` -> verschoben nach
   `/root/openchrome-rollback/00-mesa-openchrome.conf.moved`, `ldconfig` neu gelaufen.
2. `/etc/environment` von `MESA_LOADER_DRIVER_OVERRIDE` / `LIBGL_DRIVERS_PATH` befreit
   (Backup: `environment.pre-clean`).
3. Fremd-`libglapi.so.0*` aus `/usr/lib` entfernt (Backup: `usrlib/`).
4. `/usr/local/bin/openchrome-3d` installiert: setzt `LD_LIBRARY_PATH` auf
   `/opt/mesa-openchrome/lib`, `MESA_LOADER_DRIVER_OVERRIDE=via`, `LIBGL_DRIVERS_PATH=/usr/lib/dri`,
   dann `exec`. Nutzung: `openchrome-3d ./programm`
5. LightDM-Drop-in gehärtet: `StartLimitIntervalSec=120`, `StartLimitBurst=5`,
   `RestartSec=5` (Backup: `override.conf.bak`).

## Rollback (vollständig)
    sudo mv /root/openchrome-rollback/00-mesa-openchrome.conf.moved \
            /etc/ld.so.conf.d/00-mesa-openchrome.conf
    sudo cp /root/openchrome-rollback/environment.pre-clean /etc/environment
    sudo cp /root/openchrome-rollback/usrlib/libglapi.so.0* /usr/lib/
    sudo cp /root/openchrome-rollback/override.conf.bak \
            /etc/systemd/system/lightdm.service.d/override.conf
    sudo ldconfig && sudo systemctl daemon-reload && sudo systemctl restart lightdm

## Nicht betroffen
`/opt/mesa-openchrome/lib` und `/usr/lib/dri/via_dri.so` bleiben unverändert und werden
ausschließlich über den Wrapper geladen.
