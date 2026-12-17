#!/bin/bash
# Shared PSP host environment: PSPDEV/PATH + memory-stick mount detection.
# Source this file, do not execute it:  . tools/psp_env.sh
# PSP_MS_ROOT: $PSP_MS_ROOT if set, else the /run/media/$USER/* mount that
# contains PSP/GAME + MEMSTICK.IND (the PSP in USB mass-storage mode).
# Never assumes a fixed mount name - the PSP reappears under a new one
# on every reconnect.

_psp_env_fail() { echo "psp_env: $*" >&2; return 1 2>/dev/null || exit 1; }

export PSPDEV="${PSPDEV:-$HOME/pspdev}"
export PATH="$PSPDEV/bin:$PATH"

if [ -z "${PSP_MS_ROOT:-}" ]; then
  for _cand in /run/media/"$USER"/*; do
    [ -d "$_cand/PSP/GAME" ] && [ -e "$_cand/MEMSTICK.IND" ] && { PSP_MS_ROOT="$_cand"; break; }
  done
fi
export PSP_MS_ROOT

if [ -z "${PSP_MS_ROOT:-}" ] || [ ! -d "$PSP_MS_ROOT/PSP/GAME" ]; then
  _psp_env_fail "карта памяти PSP не найдена (нет /PSP/GAME). PSP должна быть в USB-режиме (Настройки -> Подключение USB), либо укажите PSP_MS_ROOT=/run/media/$USER/<mount>"
fi

command -v psp-gcc >/dev/null || _psp_env_fail "psp-gcc не найден в $PSPDEV/bin - распакуйте тулчейн в \$HOME/pspdev"
