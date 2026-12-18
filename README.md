# SuperCow PSP — исходники порта и сборщик

Нативный порт **SuperCow** (оригинал — Nevosoft, PC / Xbox 360) на C и PSPSDK для PSP.

**BUILD 128:** смерть и потеря жизни по оригиналу: 2-секундная `BT_DEATH`/`BT_DEATHFALL` пауза перед `RestartAfterLoseLife` или Game Over, респаун на чекпоинте с 3 с неуязвимости; анимированные посимвольные надписи `loselife` («Вы потеряли жизнь...») и `onemorelife`/`lastlife` («Но у вас есть еще!» / «ПОСЛЕДНЯЯ ЖИЗНЬ») из `Text.AddFunnyText` — вплытие, покачивание и исчезновение. Строки добавлены в `menu/menu.bin` (103 строки).

## XMB-ассеты (иконка/фон/видео/звук) из Steam

Ассеты меню PSP в репозиторий не входят. Скрипт `tools/build_xmb.py` скачивает публичные материалы страницы Supercow в Steam (`appid=1883570`) и собирает локальный `port/xmb/`:

```sh
python3 tools/build_xmb.py
# ICON0.PNG, PIC0.PNG, PIC1.PNG, ICON1.PMF, SND0.AT3
./rebuild.sh --test
```

- `ICON0.PNG` (144×80) и `PIC1.PNG` (480×272) получаются из `capsule_616x353.jpg` и `page_bg_raw.jpg`;
- `PIC0.PNG` (310×180, RGBA) — вырезанный логотип с капсулы;
- `ICON1.PMF` (144×80, H.264 Main 2.1 в PSMF0014) — фрагмент трейлера Steam (`dash_h264.mpd`), по умолчанию 20.25–26.05 с;
- `SND0.AT3` (ATRAC3 LP4 44.1 кГц stereo с `fact`/`smpl`) — звук того же фрагмента через `atracdenc`.

Зависимости: Python 3 + Pillow, `ffmpeg`/`ffprobe` с libx264, `atracdenc` (если его нет — скрипт собирает 0.2.3 в `tools/.cache/xmb/` при наличии `cmake`, `g++` и `libsndfile`). Скачанные данные и `port/xmb/` игнорируются git; в публичный репозиторий попадает только скрипт. Параметры: `--clip-start`, `--video-length`, `--audio-length`, `--images-only`, `--skip-video`, `--skip-sound`, `--atracdenc`.

**BUILD 127:** слои 3D-коровы приведены к оригиналу (`DrawCharacters` между слоями 5..1 и 0, бонусы, снаряды и молнии по `DrawGame`), статичные монеты рисуются в своём слое; облака `cloud1`/`cloud2` реализуют `CCloudObj` — мягкая посадка с погружением 0.02 ед/тик, частицы дыма каждые 5 тиков и 3 при посадке, молния `cloud1` на 30 урона с искрой удара и искрами героя, `cloud2` безопасно. Искра (frame 15) добавлена в `sprites/garbage.4444`.

В репозитории **нет игровых ассетов**: уровней, графики, музыки, звуков, шрифтов,
текстов и извлечённого кода/данных оригинальной игры. Для сборки нужны файлы
оригинальной игры, которые вы предоставляете локально (см. ниже). Все ресурсы
конвертируются в форматы PSP на этапе сборки скриптами из `tools/`.

## Что нужно для сборки

- Linux (x86_64) и установленный [PSPSDK](https://github.com/pspdev/pspdev) в `$HOME/pspdev`
  (или в каталоге из переменной `PSPDEV`): `psp-gcc`, `mksfoex`, `pack-pbp`,
  библиотеки `libpsp*`, `libvorbis`, `libvorbisfile`, `libogg`.
- `gcc`, `make`, `python3` с `Pillow` (`python3-pil`), `ffmpeg` и `ffprobe`.
- Лицензионная копия игры:
  1. **PC-версия — обязательно.** Каталог `game/data` установленной игры положите в
     `game-data/game/data` (или укажите путь в `SUPERCOW_DATA`).
     В нём должны быть `levels/`, `levelobjs/`, `sprites/`, `characters/`, `audio/`,
     `txt/`, `levelbacks/`, `backgrounds.txt`, `gameobjs.txt` и т.д.
  2. **Xbox 360 — опционально, но рекомендуется.** Извлечённое содержимое пакета
     Xbox 360 положите в `ref-xbox360/<id>/Content` (путь определяется автоматически)
     или укажите `SUPERCOW_XBOX_CONTENT=/путь/к/Content`. Нужны `Content/data/` и
     `Content/Audio/Supercow.xwb`, `Content/Audio/Supercow.xsb`.
     Из Xbox-данных собираются оригинальные XNB-уровни, голоса интро (`intro1..5`),
     HUD карты (`hud.4444`), рамка карты (`mapframe.4444`), второй сплэш
     (`splash2.4444`) и часть звуков. Без них сборка тоже работает (PC-вариант),
     но эти элементы будут пропущены с предупреждениями.

  Пакет Xbox 360 (STFS LIVE/PIRS/CON) можно распаковать скриптом
  `python3 tools/extract_xbox360.py <package> <output-dir>`.
  Игровые файлы и результаты конвертации перечислены в `.gitignore` и не должны
  попадать в git.

## Сборка

```sh
export PSPDEV="$HOME/pspdev"
export PATH="$PSPDEV/bin:$PATH"

BUILD_NUM=127 ./rebuild.sh --test    # сборка + хостовые тесты
# или просто:
BUILD_NUM=127 ./rebuild.sh
```

Сборка занимает несколько минут: `tools/build_dist.py` компилирует `port/` в
`port/EBOOT.PBP`, конвертирует уровни, графику, звук, шрифт и меню и собирает
готовый пакет в `dist/PSP/GAME/SUPERCOW/`. При ошибке сборки предыдущий `dist/`
не затирается.

Готовую папку `dist/PSP/GAME/SUPERCOW/` скопируйте в `ms0:/PSP/GAME/SUPERCOW/` на
PSP (или откройте `EBOOT.PBP` в PPSSPP). Для заливки на PSP по USB есть
`tools/psp_deploy.sh` (требуется смонтированная карта памяти).

Переменные окружения:

- `SUPERCOW_DATA` — путь к `game/data` PC-версии (по умолчанию `game-data/game/data`).
- `SUPERCOW_XBOX_CONTENT` — путь к `Content` Xbox 360 (по умолчанию ищется
  `ref-xbox360/*/Content`).
- `SC_PROFILE=1` / `DEBUG=1` — собрать с фазовым профайлером (`port/sc_prof.c`).
- `BUILD_NUM` — номер сборки в логах (по умолчанию `127`).

## Что собирается из чего

| Исходные данные | Инструмент | Результат в пакете |
| --- | --- | --- |
| PC `game/data` (JPGA/TGA/OGG/…) | `tools/xbox_art.py`, `jpga_convert.py` | текстуры SCPT RGBA4444/5650, атласы спрайтов |
| PC `levels/*.lev` или Xbox `levels/*/*_lev.xnb` | `tools/xnb_decode.py`, `build_dist.py` | 47 уровней кампании (+ бонус-сцена в данных) |
| `levelobjs/`, `sprites/`, `characters/`, `geomobjs/` | `build_dist.py`, `build_sprite_atlas.py`, `build_enemies.py`, `build_pickups.py` | атласы, модели, анимации |
| PC `levelobjs/{sunflower1,romashka1,tomato1}.jpg`, `particles.tga` | `tools/build_pickups.py` | `sprites/garbage.4444` (эффект очистки мусора: цветы, пыль, лепестки) |
| `ui/`, `gamemap/`, `comics/`, `pers/`, `trophies/`, `animbacks/` | `tools/build_menu_assets.py` | меню, карта, комиксы, титры, `menu.bin`, `diary.bin`, `credits.bin` |
| `backgrounds.txt` + `levelbacks/` | `tools/build_backgrounds.py` | `levelbacks/backgrounds.bin` и фоны |
| `font.tga` + `font.dat` | `tools/build_font.py` | атлас шрифта и `font.bin` |
| `txt/ru/tips.txt` | `tools/build_tips.py` | `port/sc_tips_data.h` (генерируется при сборке) |
| `audio/` + Xbox `Supercow.xwb/xsb` | `build_sounds.py`, `xwb_extract.py` | музыка, звуки, озвучка |

## Управление

| PSP | Действие |
| --- | --- |
| D-pad / аналоговый стик | движение, выбор в меню и на карте |
| ✕ | подтвердить / прыжок / открыть уровень |
| ○ | назад / прыжок в уровне |
| START | пауза в уровне, пропуск комикса, подтверждение |
| HOME | выход из игры |

## Структура

- `port/` — исходники порта (`main.c`, `sc_game.c`, `sc_audio.c`, `sc_*.c/h`, `tests/`).
- `tools/` — конвертеры ассетов, сборщик пакета, PSP-утилиты, LZX-декодер для XNB.
- `rebuild.sh` — точка входа: сборка и тесты.
- `game-data/`, `ref-xbox360/`, `assets-psp/`, `dist/`, `hw-logs/` — создаются/заполняются
  локально и исключены из git.

## Правовая информация

SuperCow и все её ассеты принадлежат правообладателям (Nevosoft и др.). Этот
репозиторий содержит только исходный код порта и инструменты преобразования и не
распространяет игровые файлы. Используйте его только с легально приобретённой
копией игры.

Сторонние компоненты: `tools/lzx/` использует libmspack (LGPL, заголовки и исходники
в `tools/lzx/mspack/`); `tools/extract_xbox360.py` основан на extract360.py
(Rene Ladan, 2-clause BSD). Лицензия на собственный код порта в репозитории не
задана — добавьте `LICENSE` перед публикацией, если выбранная лицензия нужна.
