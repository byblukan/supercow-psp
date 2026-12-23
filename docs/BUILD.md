# Сборка SuperCow PSP

[На главную](../README.md) · [История версий](../CHANGELOG.md) · [Отладка на PSP](../port/DEBUG_PSP.md)

Все команды выполняйте из корня репозитория в Bash. Для первой сборки достаточно файлов ПК-версии. Данные Xbox 360 и оформление системного меню PSP можно добавить позже и повторить сборку.

## Инструменты

- Linux (x86_64) и установленный [PSPSDK](https://github.com/pspdev/pspdev) в `$HOME/pspdev`
  (или в каталоге из переменной `PSPDEV`): `psp-gcc`, `mksfoex`, `pack-pbp`,
  библиотеки `libpsp*`, `libvorbis`, `libvorbisfile`, `libogg`.
- `gcc`, `make`, `python3` с `Pillow` (`python3-pil`), `ffmpeg` и `ffprobe`.
- Для проверки озвучки на компьютере нужны `pkg-config` и библиотека разработки Vorbis. Скрипт пропустит `test_voice`, если не найдёт `vorbisfile`.

Проверить окружение можно до копирования игровых файлов.

```bash
export PSPDEV="${PSPDEV:-$HOME/pspdev}"
export PATH="$PSPDEV/bin:$PATH"
command -v psp-gcc mksfoex pack-pbp gcc make ffmpeg ffprobe
python3 -c 'from PIL import Image'
```

## Файлы игры

Укажите абсолютный путь к установленной игре или используйте каталоги по умолчанию. Скопируйте **весь** каталог `data`, сохранив структуру и регистр имён.

```text
game-data/game/data/              # Обязательно
├── levels/1/level01.lev
├── levelobjs/
├── audio/voices_ru/
├── txt/ru/
└── … остальные файлы игры

ref-xbox360/584E07D1/Content/     # По желанию
├── data/
└── Audio/
    ├── Supercow.xwb
    └── Supercow.xsb
```

### PC-данные — обязательны

- **Версия:** русский ПК-релиз Nevosoft 2007 года, установленный из `SuperCowRus.exe` (в установке: `game/nsgame.exe` от 26.09.2007 и `game/data/` с файлами 2004–2007 гг.). Это полная версия с 47 уровнями кампании + бонус-сцена `10/level06` (всего 48 файлов `.lev`).
- **Что положить:** каталог `game/data` этой установки → `game-data/game/data` (или путь к нему в `SUPERCOW_DATA`). Внутри обязательно должны быть `levels/`, `levelobjs/`, `sprites/`, `characters/`, `geomobjs/`, `audio/{music,sounds,voices_ru}/`, `txt/ru/`, `txt/us/`, `levelbacks/`, `animbacks/`, `gamemap/`, `pers/`, `trophies/`, `ui/`, `backgrounds.txt`, `gameobjs.txt`, `font.tga`, `font.dat`, `particles.tga`. Формат `_a_*.jpg` (JPEG + raw-alpha JPGA), UTF-16 `.txt`, `.lev` и `.anm` должен быть оригинальным; именно под него написаны `tools/xbox_art.py`, `jpga_convert.py`, `build_font.py`, `build_menu_assets.py`, `build_tips.py`.
- **Контрольные суммы проверенной версии:**
  - `levels/1/level01.lev` (276129 Б): `44ee95b179fc7c89c48ef20b8b85df7dc08fd0e760eb8f9632f691f9c1294a2b`;
  - `gameobjs.txt` (5802 Б): `5065bd855082b043c2a9a10f345e69042f76ad0bbbc4c8e487ed5bf670608004`;
  - `backgrounds.txt` (10863 Б): `528ed8a91b59cc175222a0378a08008134b3315b5ab8f29413c3aa1ef517f3ea`;
  - `font.dat` (4104 Б): `9e047806bcc041f2dba96843978cec8c093d3d8da04d88637cf472f66f44008e`;
  - `txt/ru/tips.txt` (11192 Б): `05afe840ca626ad1b9407f23494e365e9bddeb924457dc16adaa92642673f9a7`.
  Если размеры/хэши не совпадают — это другая версия или перепаковка; возможны ошибки на этапах конвертации (`font`, `background texture not found`, отсутствие `txt/ru`, несовпадение размеров спрайтов).
- **Не подходит:** демо/trial-версия, English-only сборка без `txt/ru` и `audio/voices_ru`, а также Steam-переиздание 2022 года (appid `1883570`) как источник `game/data` — оно не проверялось для сборки. Steam-страница используется только скриптом `tools/build_xmb.py` для XMB-арта (иконка/видео/звук), а не как игровые данные.

### Xbox 360 Content — опционален

- **Версия:** оригинальный пакет Xbox 360 **Supercow** (релиз 24.07.2009, `SuperCow.exe`, `GameInfo.xml` с `TitleInfo ID="1481508818"`, каталог `584E07D1`). После распаковки `ref-xbox360/584E07D1/Content` (или путь в `SUPERCOW_XBOX_CONTENT`) должен содержать `data/` и `Audio/Supercow.xwb` + `Audio/Supercow.xsb`.
- Контрольные суммы проверенного Content: `Audio/Supercow.xwb` (23742464 Б) — `3482e170d1192e63d501e8bbb1a562c5242cd45d7f4f5dbfdc9550f1a214515f`; `Audio/Supercow.xsb` (12294 Б) — `3475270cd00bcd74cbe38afbdd3167e2201ca58103c689521f7da2ba0d6b8be1`.

Для распаковки пакета STFS (LIVE, PIRS или CON) используйте `python3 tools/extract_xbox360.py <package> <output-dir>`. Если каталог `Content` находится вне репозитория, задайте его путь через `SUPERCOW_XBOX_CONTENT`.

Сборщик сверяет уровни Xbox 360 с их ПК-версиями. Если конвертация XNB завершается ошибкой, он выводит предупреждение и берёт уровни из ПК-версии. Без данных Xbox будут недоступны голоса вступления, часть звуков, оформление карты и вторая заставка.

## Сборка и тесты

```bash
# Пропустите эту строку, если данные уже в game-data/game/data
export SUPERCOW_DATA="/путь/к/SuperCow/game/data"

./rebuild.sh --test
```

Для сборки без тестов выполните `./rebuild.sh`. Скрипт создаёт пакет во временном каталоге и заменяет `dist/` перед запуском тестов. Если тест завершился ошибкой, новый пакет уже может находиться в `dist/`. При успешном завершении тестов появится строка `ВСЕ ТЕСТЫ ПРОШЛИ`.

| Переменная | Назначение | По умолчанию |
| --- | --- | --- |
| `PSPDEV` | Каталог инструментов PSP | `$HOME/pspdev` |
| `SUPERCOW_DATA` | Файлы ПК-версии | `game-data/game/data` |
| `SUPERCOW_XBOX_CONTENT` | Ресурсы Xbox 360 | Первый найденный `ref-xbox360/*/Content` |
| `BUILD_NUM` | Номер сборки в журнале | `134` |
| `DEBUG=1` или `SC_PROFILE=1` | Профилирование фаз кадра | Выключено |

Для проверки уровней ПК при наличии ресурсов Xbox вызовите сборщик напрямую. Параметр `--pc-levels` влияет только на уровни.

```bash
python3 tools/build_dist.py --build-num 134 --stage 1 --level level01.lev --replace-dist --pc-levels
```

## Если сборка не удалась

| Сообщение или симптом | Что проверить |
| --- | --- |
| `psp-gcc не найден` | В каталоге `$PSPDEV/bin` должен быть исполняемый файл `psp-gcc`. |
| `Original PC game data not found` | Убедитесь, что внутри указанного каталога есть `levels/`. Частая ошибка — лишний уровень `data/data/`. |
| `incomplete game data tree` | Проверьте наличие `levelobjs/` и скопируйте остальные файлы установки. |
| Ошибка шрифта или `background texture not found` | Сверьте контрольные суммы файлов ПК-версии выше. |
| Игра запускается без части звуков Xbox | Проверьте оба файла в `Content/Audio/` и регистр имён. |

## Оформление меню PSP (XMB)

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
