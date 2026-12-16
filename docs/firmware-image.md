# Формат образу прошивки `INICIMG1`

Заголовок — 40 байт, little-endian:

| Зсув | Розмір | Поле |
| --- | --- | --- |
| 0 | 8 | magic `INICIMG1` |
| 8 | 4 | version = 1 |
| 12 | 4 | entry (адреса входу) |
| 16 | 4 | load_addr (куди розпакувати) |
| 20 | 4 | raw_size |
| 24 | 4 | comp_size |
| 28 | 4 | comp_type: 0 = raw, 1 = LZSS |
| 32 | 4 | raw_crc32 |
| 36 | 4 | hdr_crc32 (CRC32 перших 36 байт) |

Після заголовка йдуть `comp_size` байтів стисненого payload. `raw_crc32`
обчислюється над розпакованими даними.

## Стиснення LZSS

Потік складається з блоків: один байт прапорців (біти використовуються від
молодшого до старшого) і до 8 елементів:

- біт = 0: наступний байт — літеральний;
- біт = 1: наступні два байти `b0 b1`:
  - `offset = ((b1 & 0x0f) << 8 | b0) + 1` (1..4096);
  - `length = (b1 >> 4) + 3` (3..18);
  - скопіювати `length` байтів із позиції `output - offset`, перекриття
    дозволене.

## Використання

```sh
python3 tools/inic_image.py pack firmware.raw firmware.img \
    --entry 0x80001000 --load 0x80001000 --comp lzss
python3 tools/inic_image.py info firmware.img
python3 tools/inic_image.py unpack firmware.img firmware.out
```

У прошивці образу відповідає `inic_image_unpack()` із
`firmware/src/image.c`.

## Образ для Boot ROM iNIC

Boot ROM завантажує сирий образ за фіксованою адресою `0x80001000` і не
розуміє контейнер `INICIMG1`. Для першого запуску використовується файл
`firmware.bootrom.bin`:

- спочатку йдуть байти образу (код, `.rodata`, `.data`), які Boot ROM
  записує в RAM починаючи з `0x80001000`;
- у кінці — 40-байтний заголовок (little-endian), як у вендорській прошивці:

| Зсув від кінця | Розмір | Поле |
| --- | --- | --- |
| -40 | 4 | magic `0x18140801` |
| -36 | 4 | CRC32 (zlib) байтів образу до заголовка |
| -32 | 12 | version (ASCII, з нулями), тут `"open-inic"` |
| -20 | 16 | date (ASCII, з нулями) |
| -4 | 4 | розмір образу (без заголовка) |

`tools/inic_bootimg.py` додає цей заголовок до `firmware.raw.bin`.
`firmware/build/firmware.bootrom.bin` містить і сам образ, і заголовок;
драйвер `inic_dbg` перевіряє magic/розмір і заливає його через Boot ROM.

## Другий етап

Після старту першого етапу драйвер може передати образ `INICIMG1`
протоколом `IMG_START`/`IMG_DATA`/`IMG_END`. Прошивка зберігає стиснений
образ у своєму буфері, перевіряє та розпаковує його в RAM адаптера
за `load_addr` і переходить на `entry`.

Другий етап збирається з іншою базовою адресою (наприклад `0x80200000`),
щоб не перекривати перший етап (`0x80001000`):

```sh
make -C firmware BUILD_DIR=build/stage2 LOAD_ADDR=0x80200000 \
    FW_NAME=inic-open-s2
# результат: firmware/build/stage2/firmware.img
```

Драйвер завантажує його параметром `image=...` після Boot ROM-образу:

```sh
insmod inic_dbg.ko firmware=/tmp/stage1.bin image=/tmp/stage2.img
```
