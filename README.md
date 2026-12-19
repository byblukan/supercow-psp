# SuperCow PSP — исходники порта и сборщик

Лицензия: [MIT](LICENSE). Сторонние компоненты — см. [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Нативный порт **SuperCow** (оригинал — Nevosoft, PC / Xbox 360) на C и PSPSDK для PSP.

[![SuperCow на реальной PSP — смотреть 30 секунд геймплея](media/gameplay.jpg)](https://cdn.jsdelivr.net/gh/byblukan/supercow-psp@c63f295/media/gameplay.mp4)

[**Смотреть в браузере**](https://cdn.jsdelivr.net/gh/byblukan/supercow-psp@c63f295/media/gameplay.mp4) · [Скачать MP4 · 8,2 МиБ](https://raw.githubusercontent.com/byblukan/supercow-psp/main/media/gameplay.mp4)

Снято на реальной PSP до обновления звука в BUILD 132. В ролике сохранён звук обеих записей.

## Что нового

**BUILD 132** — реплики похвалы воспроизводятся из памяти отдельным каналом микшера. Вместе с EBOOT обновите `audio/sounds/praise1.ima`, `praise2.ima` и `praise3.ima`. Без них игра использует прежние OGG.

<details>
<summary>Предыдущие сборки · 128–131</summary>

**BUILD 131** — блок вывода уменьшен с 2048 до 512 кадров. В журнале загрузки `sfx_mix_us` и `voice_mix_us` показывают максимальное время от запроса до первого смешивания эффектов и речи в микросекундах, без очереди аудиоустройства.

**BUILD 130** — приоритет декодера теперь меняет только микшер после освобождения семафора. В журнале загрузки `au_wait_us` показывает максимальное суммарное время ожидания семафора за один блок звука в микросекундах.

**BUILD 129** — микшер повышает приоритет декодера, когда в очереди остаётся меньше четырёх блоков музыки. Добавлены плавное затухание и возобновление музыки при опустошении очереди. Перед началом длинной реплики игра буферизует два блока звука.

**BUILD 128:** смерть и потеря жизни по оригиналу: 2-секундная `BT_DEATH`/`BT_DEATHFALL` пауза перед `RestartAfterLoseLife` или Game Over, респаун на чекпоинте с 3 с неуязвимости; анимированные посимвольные надписи `loselife` («Вы потеряли жизнь...») и `onemorelife`/`lastlife` («Но у вас есть еще!» / «ПОСЛЕДНЯЯ ЖИЗНЬ») из `Text.AddFunnyText` — вплытие, покачивание и исчезновение. Строки добавлены в `menu/menu.bin` (103 строки).

</details>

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

## Поддерживаемая версия игры (важно для сборки)

Порт и скрипты сборки рассчитаны на **конкретную оригинальную версию Supercow / «Супер Корова»**; произвольные переиздания и перепаковки не гарантируют сборку.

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
- Из Xbox-данных берутся XNB-уровни (они сверяются с PC-копиями), голоса интро, `hud`/`mapframe`/`splash2` и часть звуков (`Supercow.xwb` разбирается как XWB v43 / 376 волн). Без Content сборка идёт в PC-варианте с предупреждениями и без части элементов; несовместимый/чужой XWB лучше не подкладывать — уберите каталог `ref-xbox360` или задайте `--pc-levels`/пустой `SUPERCOW_XBOX_CONTENT`.

## Что нужно для сборки

- Linux (x86_64) и установленный [PSPSDK](https://github.com/pspdev/pspdev) в `$HOME/pspdev`
  (или в каталоге из переменной `PSPDEV`): `psp-gcc`, `mksfoex`, `pack-pbp`,
  библиотеки `libpsp*`, `libvorbis`, `libvorbisfile`, `libogg`.
- `gcc`, `make`, `python3` с `Pillow` (`python3-pil`), `ffmpeg` и `ffprobe`.
- Лицензионная копия игры:
  1. **PC-версия — обязательно:** русский ПК-релиз Nevosoft 2007 года (см. раздел «Поддерживаемая версия игры»). Каталог `game/data` положите в `game-data/game/data` (или укажите путь в `SUPERCOW_DATA`).
  2. **Xbox 360 — опционально, но рекомендуется:** оригинальный пакет Supercow (2009), распакованный в `ref-xbox360/584E07D1/Content` (или `SUPERCOW_XBOX_CONTENT`), с `data/` и `Audio/Supercow.xwb` + `Audio/Supercow.xsb` (точные версии и хэши — в разделе «Поддерживаемая версия игры»).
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

BUILD_NUM=132 ./rebuild.sh --test    # сборка + хостовые тесты
# или просто:
BUILD_NUM=132 ./rebuild.sh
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
- `BUILD_NUM` — номер сборки в логах (по умолчанию `132`).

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

## Благодарности

Отдельная благодарность — проекту рекомпиляции игры для Xbox 360
[cowmoonity/xbox-recomp](https://github.com/cowmoonity/xbox-recomp): его
исходники использованы как эталон оригинальной логики и поведения игры при
создании порта для PSP.

## Правовая информация

SuperCow и все её ассеты принадлежат правообладателям (Nevosoft и др.). Этот
репозиторий содержит только исходный код порта и инструменты преобразования и не
распространяет игровые файлы. Используйте его только с легально приобретённой
копией игры.

Собственный код порта и инструментов распространяется по лицензии **MIT**
(см. `LICENSE`). Сторонние компоненты сохраняют свои лицензии (подробности —
в `THIRD_PARTY_NOTICES.md`): `tools/lzx/` использует libmspack (LGPL-2.1,
полный текст в `tools/lzx/COPYING.LGPL-2.1`); `tools/extract_xbox360.py` основан
на extract360.py (Rene Ladan, 2-clause BSD).
