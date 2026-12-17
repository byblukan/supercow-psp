#!/bin/bash
# Deploy to the real PSP over USB mass storage, file by file, hash-verified.
#
#   ./tools/psp_deploy.sh                     # dist/ как есть (release)
#   ./tools/psp_deploy.sh --build-debug 70    # EBOOT с профайлером поверх dist-ассетов
#   ./tools/psp_deploy.sh --eboot-only dist/PSP/GAME/SUPERCOW/EBOOT.PBP
#   BUILD_NUM=70 ./tools/psp_deploy.sh --build-debug
#
# Rules learned on hardware (see port/DEBUG_PSP.md):
# - USB copies can drop files silently: copy file by file, sha256 both sides.
# - The old EBOOT is backed up to hw-logs/backups/<stamp>/ BEFORE overwrite.
# - Nothing is deleted on the stick; the game folder is overwritten in place
#   (the stick is at ~98%: there is room for the game, not for a second copy).
# - Assets come from dist/ built by ./rebuild.sh; this script never repacks.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"
. tools/psp_env.sh

MODE="dist"; BUILD_NUM="${BUILD_NUM:-70}"; EBOOT_SRC=""
while [ $# -gt 0 ]; do
  case "$1" in
    --build-debug) MODE="debug"; BUILD_NUM="${2:-$BUILD_NUM}"; shift 2 || shift ;;
    --eboot-only)  MODE="eboot"; EBOOT_SRC="${2:?нужен путь к EBOOT.PBP}"; shift 2 ;;
    --dist)        MODE="dist"; shift ;;
    -h|--help)     sed -n '2,20p' "$0"; exit 0 ;;
    *) echo "psp_deploy: неизвестный аргумент $1" >&2; exit 2 ;;
  esac
done

GAME_DIR="$PSP_MS_ROOT/PSP/GAME/SUPERCOW"
STAMP="$(date +%Y%m%d-%H%M%S)"
echo "Карта PSP: $PSP_MS_ROOT ($(df -h --output=avail "$PSP_MS_ROOT" | tail -1 | tr -d ' ') свободно)"

mkdir -p "$GAME_DIR"
if [ -f "$GAME_DIR/EBOOT.PBP" ]; then
  BAK="hw-logs/backups/$STAMP"
  mkdir -p "$BAK"
  cp -p "$GAME_DIR/EBOOT.PBP" "$BAK/EBOOT.PBP"
  sha256sum "$BAK/EBOOT.PBP" | tee "$BAK/EBOOT.PBP.sha256"
  echo "Старый EBOOT сохранён: $BAK/EBOOT.PBP"
fi

verify() { # file-on-pc file-on-psp
  local a b
  a="$(sha256sum "$1" | cut -d' ' -f1)"; b="$(sha256sum "$2" | cut -d' ' -f1)"
  [ "$a" = "$b" ] || { echo "ХЭШ НЕ СОВПАЛ: $2" >&2; exit 1; }
}

copy_tree() { # src dst  (file by file, hash-verified)
  local src="$1" dst="$2" f rel
  while IFS= read -r -d '' f; do
    rel="${f#$src/}"
    mkdir -p "$(dirname "$dst/$rel")"
    cp -p "$f" "$dst/$rel"
    verify "$f" "$dst/$rel"
  done < <(find "$src" -type f -print0 | sort -z)
}

if [ "$MODE" = "debug" ]; then
  echo "Сборка DEBUG (профайлер включён) BUILD_NUM=$BUILD_NUM ..."
  make -C port -B BUILD_NUM="$BUILD_NUM" DEBUG=1 >/dev/null
  mkdir -p "hw-logs/build$BUILD_NUM"
  cp -p port/supercow-psp.elf "hw-logs/build$BUILD_NUM/supercow-psp.elf"
  cp -p port/EBOOT.PBP "hw-logs/build$BUILD_NUM/EBOOT.PBP"
  EBOOT_SRC="port/EBOOT.PBP"
  echo "ELF для addr2line/gdb: hw-logs/build$BUILD_NUM/supercow-psp.elf"
  [ -d dist/PSP/GAME/SUPERCOW ] || { echo "dist/ нет - сначала ./rebuild.sh" >&2; exit 1; }
  echo "Копирую ассеты dist/ (EBOOT последним, отдельно)..."
  copy_tree dist/PSP/GAME/SUPERCOW "$GAME_DIR"
  # copy_tree above also copied the release EBOOT; overwrite with debug one:
  cp -p "$EBOOT_SRC" "$GAME_DIR/EBOOT.PBP"; verify "$EBOOT_SRC" "$GAME_DIR/EBOOT.PBP"
elif [ "$MODE" = "eboot" ]; then
  cp -p "$EBOOT_SRC" "$GAME_DIR/EBOOT.PBP"; verify "$EBOOT_SRC" "$GAME_DIR/EBOOT.PBP"
else
  [ -d dist/PSP/GAME/SUPERCOW ] || { echo "dist/ нет - сначала ./rebuild.sh" >&2; exit 1; }
  copy_tree dist/PSP/GAME/SUPERCOW "$GAME_DIR"
fi

sync
echo "Готово. sha256 EBOOT на PSP:"
sha256sum "$GAME_DIR/EBOOT.PBP"
echo "Безопасно извлеките PSP в XMB (Settings -> USB -> отключить) или просто отсоедините кабель после sync."
echo "Следующий шаг: запустите игру, 30-60 секунд поиграйте в уровень, выйдите HOME, затем ./tools/psp_pull_logs.sh"
