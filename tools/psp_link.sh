#!/bin/bash
# PSPLink over USB (tier 2 debugging): interactive shell + gdb server.
#
# This script never downloads anything and never kills usbhostfs_pc.
# Killing usbhostfs_pc mid-transfer leaves the PSP side in a connect/reset
# loop (~1/sec) - always leave pspsh with `exit` first (see DEBUG_PSP.md).
#
#   ./tools/psp_link.sh          # checks state, then runs usbhostfs_pc in port/
#   ...second terminal...        pspsh   (at host0:/> type ./supercow-psp.prx)
#   gdb: psp-gdb port/supercow-psp.elf  ->  target remote :10001   (after `debug` in pspsh)
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"
. tools/psp_env.sh 2>/dev/null || export PSPDEV="${PSPDEV:-$HOME/pspdev}" PATH="$HOME/pspdev/bin:$PATH"

command -v usbhostfs_pc >/dev/null || { echo "usbhostfs_pc не найден ($PSPDEV/bin)" >&2; exit 1; }
command -v pspsh >/dev/null || { echo "pspsh не найден" >&2; exit 1; }

DEV="$(lsusb -d 054c: 2>/dev/null | grep -oE '054c:[0-9a-f]{4}' | head -1 || true)"
case "$DEV" in
  054c:01c9) echo "PSP в режиме PSPLink (01c9) - хорошо, запускаю usbhostfs_pc." ;;
  054c:01c8) cat >&2 <<'EOF'
PSP сейчас в USB mass-storage режиме (054c:01c8): карта видна как диск,
но PSPLink/gdb не работают. Чтобы переключиться:
  1. Отсоедините USB (или XMB: USB-подключение отключить).
  2. Запустите PSPLink из XMB (PSP/GAME/psplink, установлен v3.2.1),
     снова подключите кабель: устройство станет 054c:01c9 "PSP Type B".
  3. udev-правило 50-psplink.rules на этой машине уже установлено
     (054c:01c9, MODE 0666).
EOF
    exit 1 ;;
  *) echo "PSP по USB не видна (ожидался 054c:01c9), lsusb: ${DEV:-нет}" >&2; exit 1 ;;
esac

[ -f port/supercow-psp.prx ] || echo "ВНИМАНИЕ: port/supercow-psp.prx нет - соберите: make -C port prx BUILD_NUM=70"

echo "Терминал 1 (этот): usbhostfs_pc в port/ - НЕ закрывайте окно во время работы."
echo "Терминал 2: pspsh   ->   host0:/> ./supercow-psp.prx   (или: debug supercow-psp.prx для gdb :10001)"
echo "Без tty тоже работает (проверено): pspsh -e modlist / -e thlist / -e './supercow-psp.prx'"
echo "Выход - сначала 'exit' в pspsh, потом Ctrl+C здесь."
echo "Примечание: pspcap в SEPLUGINS/PLUGINS.TXT должен быть off - иначе USB занят 054c:01cf (pspcap), а не 01c9 (PSPLink)."
cd port
exec usbhostfs_pc
