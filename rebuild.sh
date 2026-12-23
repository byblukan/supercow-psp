#!/bin/bash
# Пересборка игры: EBOOT.PBP + дистрибутив dist/PSP.
#   ./rebuild.sh            — только сборка (BUILD_NUM по умолчанию 134)
#   BUILD_NUM=134 ./rebuild.sh
#   DEBUG=1 BUILD_NUM=134 ./rebuild.sh — профайлер фаз кадра включён (sc_prof.c)
# Оригинальные данные игры должны лежать в game-data/game/data (или в
# SUPERCOW_DATA), извлечённый Xbox 360 Content — в ref-xbox360/*/Content
# (или в SUPERCOW_XBOX_CONTENT); ассеты в репозиторий не входят.
#   ./rebuild.sh --test     — дополнительно прогнать юнит-тесты на хосте
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"

export PSPDEV="${PSPDEV:-$HOME/pspdev}"
export PATH="$PSPDEV/bin:$PATH"
N="${BUILD_NUM:-134}"
# DEBUG=1 -> SC_PROFILE=1 for the PSP binary (host unit tests stay -O2).
if [ "${DEBUG:-0}" = "1" ]; then export SC_PROFILE=1; fi

if ! command -v psp-gcc >/dev/null; then
  echo "psp-gcc не найден. Распакуйте тулчейн: tar -xzf pspdev-ubuntu-latest-x86_64.tar.gz -C \"\$HOME\"" >&2
  exit 1
fi

python3 tools/build_dist.py --build-num "$N" --stage 1 --level level01.lev --replace-dist
sha256sum port/EBOOT.PBP dist/PSP/GAME/SUPERCOW/EBOOT.PBP

if [ "${1:-}" = "--test" ]; then
  T=$(mktemp -d)
  trap 'rm -rf -- "$T"' EXIT
  PACKAGE=dist/PSP/GAME/SUPERCOW
  gcc -O2 -Wall -Iport port/tests/test_save.c -o "$T/test_save"
  "$T/test_save"
  gcc -O2 -Wall -Iport port/tests/test_sounds.c port/sc_game.c port/sc_level.c -lm -o "$T/test_sounds"
  "$T/test_sounds" "$PACKAGE/audio/sounds"
  if pkg-config --exists vorbisfile; then
    gcc -O2 -Wall -Iport port/tests/test_voice.c -lvorbisfile -o "$T/test_voice"
    "$T/test_voice" "$PACKAGE"/audio/sounds/praise{1,2,3}.ogg
  fi
  gcc -O2 -Wall -Iport port/tests/test_text.c -o "$T/test_text"
  "$T/test_text" "$PACKAGE/font/font.bin" "$PACKAGE/menu/diary.bin"
  gcc -O2 -Wall -Iport port/tests/test_visual.c -lm -o "$T/test_visual"
  "$T/test_visual"
  LEVELS="$PACKAGE/levels"
  gcc -O2 -Wall -Iport port/tests/test_camera.c port/sc_camera.c port/sc_game.c port/sc_level.c -lm -o "$T/test_camera"
  "$T/test_camera" "$LEVELS"/*/*.lev | tail -1
  gcc -O2 -Wall -Iport port/tests/test_patrol.c port/sc_level.c -lm -o "$T/test_patrol"
  "$T/test_patrol" "$LEVELS"/*/*.lev
  gcc -O2 -Wall -Iport port/tests/test_game.c port/sc_game.c -lm -o "$T/test_game"
  "$T/test_game"
  gcc -O2 -Wall -Iport port/tests/test_level.c port/sc_level.c -o "$T/test_level"
  "$T/test_level"
  gcc -O2 -Wall -Iport port/tests/test_all_levels.c port/sc_level.c -o "$T/test_all_levels"
  "$T/test_all_levels" "$LEVELS" | tail -1
  gcc -O2 -Wall -Iport port/tests/test_all_game_levels.c port/sc_game.c port/sc_level.c -lm -o "$T/test_all_game_levels"
  "$T/test_all_game_levels" "$LEVELS" | tail -1
  gcc -O2 -Wall -Iport port/tests/test_playthrough.c port/sc_game.c port/sc_level.c -lm -o "$T/test_playthrough"
  "$T/test_playthrough" "$LEVELS/1/level01.lev"
  # Keep the default 48-level run intact. Verify a second route through 7-5.
  gcc -O2 -Wall -DPT_JUMP_INTERVAL=46 -Iport port/tests/test_playthrough.c port/sc_game.c port/sc_level.c -lm -o "$T/test_route75"
  "$T/test_route75" "$LEVELS/7/level05.lev"
  gcc -O2 -Wall -Iport port/tests/test_enemy_poses.c port/sc_character.c port/sc_game.c -lm -o "$T/test_enemy_poses"
  "$T/test_enemy_poses" "$PACKAGE/characters"
  gcc -O2 -Wall -Iport port/tests/test_character.c port/sc_character.c -lm -o "$T/test_character"
  DATA_DIR="${SUPERCOW_DATA:-game-data/game/data}"
  "$T/test_character" "$DATA_DIR/characters/cow.skl" "$DATA_DIR/characters" | tail -1
  gcc -O2 -Wall -Iport port/tests/test_snail.c port/sc_game.c port/sc_level.c -lm -o "$T/test_snail"
  "$T/test_snail" "$LEVELS"
  gcc -O2 -Wall -Iport port/tests/test_ground_objects.c port/sc_game.c port/sc_level.c -lm -o "$T/test_ground_objects"
  "$T/test_ground_objects" "$LEVELS/1/level01.lev"
  gcc -O2 -Wall -Iport port/tests/test_level02.c port/sc_game.c port/sc_level.c -lm -o "$T/test_level02"
  "$T/test_level02" "$LEVELS/1/level02.lev"
  gcc -O2 -Wall -Iport port/tests/test_tasks.c port/sc_game.c port/sc_level.c -lm -o "$T/test_tasks"
  "$T/test_tasks"
  gcc -O2 -Wall -Iport port/tests/test_hazards.c port/sc_game.c port/sc_level.c -lm -o "$T/test_hazards"
  "$T/test_hazards"
  gcc -O2 -Wall -Iport port/tests/test_bonuses.c port/sc_game.c port/sc_level.c -lm -o "$T/test_bonuses"
  "$T/test_bonuses"
  gcc -O2 -Wall -Iport port/tests/test_enemies.c port/sc_game.c port/sc_level.c -lm -o "$T/test_enemies"
  "$T/test_enemies"
  gcc -O2 -Wall -Iport port/tests/test_behaviors.c port/sc_game.c port/sc_level.c -lm -o "$T/test_behaviors"
  "$T/test_behaviors"
  gcc -O2 -Wall -Iport -idirafter "$PSPDEV/psp/include" -idirafter "$PSPDEV/psp/sdk/include" \
      port/tests/test_sprite.c port/sc_sprite.c port/sc_tex.c -o "$T/test_sprite"
  "$T/test_sprite" "$PACKAGE/sprites/levelobj_atlas.idx" \
                     "$PACKAGE/sprites/levelobj_atlas0.4444" \
                     "$PACKAGE/sprites/levelobj_atlas1.4444"
  gcc -O2 -Wall -Iport -idirafter "$PSPDEV/psp/include" -idirafter "$PSPDEV/psp/sdk/include" \
      port/tests/test_tex.c port/sc_tex.c -o "$T/test_tex"
  "$T/test_tex" "$PACKAGE/ui/"*.4444 "$PACKAGE/menu/loadscreen.4444" "$PACKAGE/menu/loadbar.4444" "$PACKAGE/sprites/garbage.4444"
  echo "ВСЕ ТЕСТЫ ПРОШЛИ"
fi
