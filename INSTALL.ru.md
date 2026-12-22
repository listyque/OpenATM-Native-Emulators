[English](INSTALL.md) · **Русский**

# 35 ядер · 52 системы

**[35 ядер · 52 системы · Project X](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/OpenATM-35-project-x.zip)**　·　**[35 ядер · 52 системы · XGB35](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/OpenATM-35-xgb35.zip)**

После установки [OpenATM SD Preview 1](https://github.com/listyque/OpenATM/blob/main/install/README.ru.md#sd-preview) распакуйте **один** полный ZIP для своей модели в корень карты. Объедините папки, разрешите замену совпавших файлов. Архив восстанавливает ядра Preview 1 и создаёт каталоги для ваших игр. Если вы обновляли отдельные ядра вручную, сначала сохраните их копии.

| Sega / Nintendo | Папка на карте |
|---|---|
| Mega Drive / Genesis | `Roms/MD/` |
| Super Nintendo / SNES | `Roms/SFC/` |
| Master System | `Roms/MS/` |
| Game Gear | `Roms/GG/` |
| SG-1000 | `Roms/SG1000/` |
| Sega CD | `Roms/SEGACD/` |
| 32X | `Roms/THIRTYTWOX/` |

В меню ищите **Mega Drive** и **Super Nintendo**. Положите игры прямо в соответствующую папку. При скрытии пустых платформ система появится после добавления игр и перезапуска лаунчера. Мини-пакеты ниже требуют установленной среды Preview 1. ROM и заводские BIOS не включены.

[Sega · PicoDrive](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/OpenATM-Sega.zip)　·　[SNES · Snes9x 2005](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/OpenATM-SNES.zip)　·　[SHA-256](https://github.com/listyque/OpenATM-Native-Emulators/releases/download/arm-packs-1/SHA256SUMS)

## Обновление ядер · ARMv7

Для **уже настроенной карты**. Сборка из исходников для XGB35 и Project X. Во всех четырёх случаях заменяется один файл. Распакуйте ZIP на компьютере. Если указанного файла на карте нет, остановитесь. При первой установке потребуется подходящая среда запуска.

| Что запускаете | ZIP | Какой файл заменить |
| --- | --- | --- |
| OpenATM Retro Launcher · NES | [FCEUmm · musl](downloads/OpenATM-NES.zip) | `openatm/emulators/cores/fceumm_libretro.so` |
| PORTS · N64 Native | [N64 · ARM JIT + NEAD](downloads/OpenATM-N64.zip) | `ports/openatm-n64-rc1/native.so` |
| PORTS · ATM PSX | [PSX · ARM JIT + CHD](downloads/OpenATM-PSX.zip) | `ports/openatm-psx-rc1/atm-psx.so` |
| RetroArch · SuperX / Onion | [FCEUmm · glibc](downloads/RetroArch-ARMv7-glibc-NES.zip) | `fceumm_libretro.so` в текущем каталоге ядер |

[Контрольные суммы](downloads/SHA256SUMS) · [Сборка](BUILD.md) · [Прошивки и восстановление](https://github.com/listyque/OpenATM/blob/main/install/README.ru.md)

## Установка и откат

1. Выключите приставку. Скопируйте карту, включая настройки и сохранения. Отдельно сохраните исходный файл ядра вне карты. Запишите путь.
2. В PowerShell откройте папку загрузок и выполните `Get-FileHash .\OpenATM-NES.zip -Algorithm SHA256`. Подставьте имя своего архива и сравните все 64 символа с SHA256SUMS. При расхождении загрузите заново.
3. Скопируйте только выбранный файл из таблицы в тот же каталог на карте. Папка OpenATM-Guides содержит документацию, лицензии и исходники для ПК. Сохраните права доступа при работе с Linux-разделом. Безопасно извлеките карту.
4. Включите приставку и проверьте запуск собственной игры. **A** открывает пункт меню, **B** возвращает назад. Если меню закрывается или появился чёрный экран, выключите приставку, верните исходный файл и проверьте ту же игру.

## Проверка запуска

* **NES** — откройте FC в Launcher и выберите знакомый файл .nes. Ядро FCEUmm также используется для FDS. Системные файлы в ZIP отсутствуют.
* **N64 и PSX** — используйте существующие ярлыки PORTS с поддержкой SGX и GLES2. Для стандартного ярлыка N64 нужен собственный образ `Roms/N64/OpenATM N64.z64`, для PSX — `Roms/PS/OpenATM PSX.chd`. Сохраните оригинал. Для других ярлыков основа имени образа совпадает с именем .sh. Обычные пункты N64 и PS в Retro Launcher используют другие ядра.
* **SuperX и Onion** — в RetroArch проверьте каталог ядер и архитектуру. Для 32-битной ARMv7 hard-float с NEON и glibc используйте вариант glibc. В изученных деревьях каталоги — `cfw/retroarch/cores` и `RetroArch/.retroarch/cores`. Выберите FCEUmm через Load Core, затем .nes через Load Content. Поддержка конкретной версии оболочки требует проверки.

## Статус

Предварительные сборки. На ПК прошли тесты CPU N64 и SPU PSX. В ARM QEMU прошли 4096 проверок JIT и 262 144 вектора GTE. На консолях эти новые библиотеки пока не проверены. ZIP не содержит полной прошивки, видеодрайверов, игр, BIOS или патчей игр.


## Каталог систем

Проверены маршруты запуска 52 систем и загрузка 35 ядер в ARM QEMU. Форматы приведены по фильтру лаунчера. Совместимость с конкретной игрой зависит от ядра и BIOS.

| Platform | ROM folder | Core | File extensions |
|---|---|---|---|
| Super Nintendo | `Roms/SFC/` | snes9x2005 | sfc smc fig |
| Mega Drive | `Roms/MD/` | picodrive | md gen smd bin |
| PlayStation | `Roms/PS/` | pcsx_rearmed | cue chd pbp m3u iso ccd |
| NES / Famicom | `Roms/FC/` | fceumm | nes unf unif |
| Famicom Disk System | `Roms/FDS/` | fceumm | fds qd |
| Nintendo 64 | `Roms/N64/` | mupen64plus_next | n64 v64 z64 |
| Satellaview | `Roms/SATELLAVIEW/` | snes9x2005 | bs sfc smc |
| Super Game Boy | `Roms/SGB/` | gambatte | gb gbc sgb |
| Master System | `Roms/MS/` | picodrive | sms bin |
| SG-1000 | `Roms/SG1000/` | picodrive | sg sg1 bin |
| Sega CD | `Roms/SEGACD/` | picodrive | cue chd iso m3u |
| Sega 32X | `Roms/THIRTYTWOX/` | picodrive | 32x bin |
| PC Engine | `Roms/PCE/` | mednafen_pce_fast | pce sgx bin |
| PC Engine CD | `Roms/PCECD/` | mednafen_pce_fast | cue chd iso m3u |
| Atari 2600 | `Roms/ATARI/` | stella2014 | a26 bin |
| Atari 5200 | `Roms/ATARI5200/` | atari800 | a52 bin car |
| Atari 7800 | `Roms/ATARI7800/` | prosystem | a78 bin |
| ColecoVision | `Roms/COLECO/` | bluemsx | col rom bin |
| Intellivision | `Roms/INTV/` | freeintv | int bin rom |
| Vectrex | `Roms/VECTREX/` | vecx | vec bin |
| Odyssey2 | `Roms/ODYSSEY2/` | o2em | bin rom |
| Game Boy | `Roms/GB/` | gambatte | gb dmg |
| Game Boy Color | `Roms/GBC/` | gambatte | gb gbc |
| Game Boy Advance | `Roms/GBA/` | gpsp | gba agb |
| Nintendo DS | `Roms/NDS/` | desmume2015 | nds |
| Game & Watch | `Roms/GW/` | gw | mgw |
| Virtual Boy | `Roms/VB/` | mednafen_vb | vb vboy |
| Game Gear | `Roms/GG/` | picodrive | gg sms |
| Neo Geo Pocket | `Roms/NGP/` | mednafen_ngp | ngp ngc npc |
| WonderSwan | `Roms/WS/` | mednafen_wswan | ws wsc pc2 |
| Atari Lynx | `Roms/LYNX/` | handy | lnx lyx o |
| Pokémon Mini | `Roms/POKEMINI/` | pokemini | min |
| PlayStation Portable | `Roms/PSP/` | ppsspp | iso cso pbp chd |
| Arcade | `Roms/ARCADE/` | mame2003_plus |  |
| MAME | `Roms/MAME/` | mame2003_plus | chd |
| FinalBurn | `Roms/FBA/` | fbneo_new |  |
| Capcom CPS-1 | `Roms/CPS1/` | fbneo_new |  |
| Capcom CPS-2 | `Roms/CPS2/` | fbneo_new |  |
| Capcom CPS-3 | `Roms/CPS3/` | fbneo_new | chd |
| Neo Geo | `Roms/NEOGEO/` | fbneo_new |  |
| Neo Geo CD | `Roms/NEOCD/` | fbneo_new | cue chd iso m3u |
| Arcade Shooters | `Roms/Shoot/` | mame2003_plus |  |
| MS-DOS | `Roms/DOS/` | dosbox_pure | exe com bat dosz conf |
| MSX | `Roms/MSX/` | bluemsx | rom dsk cas mx1 mx2 |
| Commodore 64 | `Roms/C64/` | vice_x64 | d64 t64 tap prg crt g64 |
| Amiga | `Roms/AMIGA/` | puae2021 | adf hdf lha ipf m3u |
| ZX Spectrum | `Roms/SPECTRUM/` | fuse | tap tzx z80 sna szx |
| Amstrad CPC | `Roms/CPC/` | cap32 | dsk cdt sna |
| Atari 8-bit | `Roms/ATARI800/` | atari800 | atr xex atx |
| PICO-8 | `Roms/PICO/` | fake08 | p8 png |
| TIC-80 | `Roms/TIC/` | tic80 | tic |
| ScummVM | `Roms/SCUMMVM/` | scummvm | scummvm |
