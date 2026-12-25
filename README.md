# inic-open — відкрита прошивка та драйвер для iNIC Ralink RT3883

Окремий проєкт для відкритої прошивки Wi‑Fi адаптера iNIC (Ralink RT3883,
EasyBox 904 xDSL) і нового драйвера для неї.

Поточна стадія — **завантаження прошивки в адаптер і зв’язок із драйвером**:

- формат власного образу прошивки (`INICIMG1`) із CRC32 та стисненням LZSS;
- розпакування образу в адаптері (`firmware/src/image.c`, `lzss.c`);
- простий протокол кадрів між прошивкою та драйвером
  (`include/inic_proto.h`, `firmware/src/proto.c`);
- мінімальний Ethernet/RGMII-транспорт на боці RT3883
  (`firmware/arch/mips/eth.c`, Frame Engine/PDMA, опитування без переривань);
- доступ до Wi‑Fi-ядра RT3883 (`firmware/src/wifi.c`): регістри MAC
  за адресою `0x10180000` та EEPROM за `0x1F040000`, повідомлення `WIFI_INFO`;
- ініціалізація Wi‑Fi MAC/BBP/RF для RT3883 + RF3853 за послідовністю
  mainline `rt2800soc`/`rt2800lib`: повна таблиця `rt2800_init_registers`
  (`firmware/src/rt2800_regs.h`), BBP/RFCSR, повідомлення `WIFI_INIT`
  і команда `inicctl wifi-init`;
- вибір каналу RF3853 (20/40 МГц, HT40 для AP прапорцями `ht40`/`ht40-`) за `rt2800_config_channel_rf3853`:
  таблиця `rf_vals_3853`, BBP-налаштування RT3883, попередня калібровка
  частоти, потужність і LNA з EEPROM, `TX_BAND_CFG`/`TX_PIN_CFG`,
  повідомлення `WIFI_CHANNEL` і команда `inicctl channel <n>`;
- мінімальний драйвер `inic_dbg`: транспорт кадрів EtherType `0x88B5`,
  `/dev/inic_dbg`, Ethernet-інтерфейс `inicsta0` для STA на одному радіо
  (`sta_ifname`, `sta_radio`, `sta_mac`) і завантажувач прошивки через Boot ROM (RACFG, EtherType
  `0xFFFF`, скидання iNIC через GPIO 533);
- MIPS-прошивка з точкою входу `0x80001000` (`firmware/arch/mips`,
  `firmware/src/main.c`).

- мінімальна 802.11 точка доступу (`firmware/src/ap.c`): beacon, probe,
  open-автентифікація, асоціація, міст 802.11 <-> Ethernet, power-save
  буферизація (TIM, відповідь на PS-Poll), DTIM-буферизація group-трафіку,
  таймаути неактивних станцій, WPA2-PSK/CCMP і WPA3-Personal (SAE група
  19, обов'язковий PMF, EAPOL-Key v0 з AES-CMAC, IGTK KDE; 4-way
  handshake, GTK, груповий rekey за таймером, пул ентропії для
  ANonce/GTK, софтове шифрування в `crypto.c`), повідомлення
  `AP_START`/`AP_STOP`/`AP_STATUS`/`AP_DATA`, команди `inicctl ap-*` і
  DHCP/ARP/ICMP для шлюзу 192.168.4.1.
  Дивіться `docs/protocol.md`, розділ «Точка доступу». Підтримується HT40
  (40 МГц, HT Capabilities/Operation, QoS Data, HT MCS7); HT20/VHT немає.
  На EasyBox перевірено AP на 5 ГГц (відкрита мережа, power save, DTIM)
  і на 2.4 ГГц на OpenWrt 25.12 з нашим драйвером: WPA2-PSK/CCMP з
  ноутбуком (Intel 7265) — handshake, DHCP 192.168.4.10, ping 10/10;
  груповий rekey (rekey 10 с) і power save — ping 10/10 до і після rekey.
  WPA3-Personal (SAE + PMF, `wpa3` у `inicctl ap-start`) на 5 ГГц
  (канал 36, `rekey 10`) з тим самим ноутбуком — SAE, 4-way, DHCP
  192.168.4.10, ping 10/10, rekey з новим IGTK кожні 10 с.
  HT40 перевірено на 2.4 ГГц (`ht40`/`ht40-`, канал 6, WPA2) і на 5 ГГц
  (`ht40`, канал 36, WPA3): швидкість 135 Мбіт/с, DHCP, ping 10/10,
  `dropped: 0`; broadcast від станції (QoS Data з No-Ack) у WPA2 HT40
  проходить без втрат.
- мінімальний 802.11 клієнт (STA) (`firmware/src/sta.c`): Open System
  auth, асоціація, дані ToDS/FromDS, відкрита мережа або WPA2-PSK (CCMP) з
  софтовим handshake і шифруванням (`firmware/src/crypto.c`); повідомлення
  `STA_*` і команди `inicctl sta-*`, плюс мінімальний DHCP-клієнт
  (discover/request/ack, renew на T1) та ARP/ICMP-відповідачі для
  отриманої адреси (дивись `docs/protocol.md`, поля
  `dhcp_state/ip/mask/gw/dns` у `inic_sta_status_hdr`). Перевірено на
  EasyBox: 2.4 ГГц проти AP ноутбука, 5 ГГц проти FRITZ!Box 5690 MX
  (WPA2-PSK/CCMP, group rekey, DHCP 192.168.178.x, ARP/ICMP і ping через
  `inicsta0`).
  Якщо 2 с немає beacon, STA скидає з'єднання, зберігає BSSID і шукає цю
  точку доступу на каналах діапазону; знайшовши, підключається сама.

## Структура

```
include/                 спільні заголовки протоколу та образу
firmware/                код прошивки для адаптера (MIPS32 little-endian)
  arch/mips/             стартовий код, лінкер-скрипт, Ethernet-транспорт
  src/image.c, lzss.c    розпакування образу прошивки
  src/proto.c            обробка кадрів від драйвера (HELLO, PING, LOG, WIFI_*, AP_*)
  src/ap.c               802.11 AP: beacon, MLME, міст 802.11 <-> Ethernet
  src/main.c             точка входу прошивки та слабкі HAL-хуки
driver/                  Linux-модуль inic_dbg (транспорт і завантажувач)
tools/                   inic_image.py, inic_bootimg.py, inicctl.c, inic_boot.c
tests/                   host-тести для образу та протоколу
docs/                    опис протоколу й форматів образу
```

## Швидка перевірка

```sh
make test
make firmware-mips CROSS_COMPILE=/шлях/до/mips-openwrt-linux-
make tools
```

Для MIPS-збірки використовується little-endian, тому у `CROSS_COMPILE`
має бути тулчейн, який приймає `-EL` (наприклад, OpenWrt
`mips_24kc_gcc-.../mips-openwrt-linux-`). Результат:

- `firmware/build/firmware.elf` — ELF з точкою входу `0x80001000`;
- `firmware/build/firmware.bootrom.bin` — образ для Boot ROM iNIC:
  сирий код за адресою `0x80001000` плюс 40-байтний CRC-заголовок
  (`tools/inic_bootimg.py`).

`make test` перевіряє пакування/розпакування LZSS та сирого образу, CRC,
пошкодження заголовка/даних, а також відповіді протоколу на HELLO/PING/LOG.

## Драйвер і завантаження прошивки на EasyBox

Модуль реєструє транспорт для EtherType `0x88B5` (протокол `inic-open`)
і EtherType `0xFFFF` (Boot ROM RACFG), а також `/dev/inic_dbg`.
Параметри модуля:

- `ifname` — інтерфейс, підключений до iNIC (типово `wlan`);
- `reset_gpio` — лінія скидання iNIC (типово `533`, тобто GPIO 21 на VR9);
- `firmware` — шлях до Boot ROM-образу; якщо задано, модуль при завантаженні
  скидає iNIC, чекає `BOOT_NOTIFY`, заливає образ частинами по 1024 байти
  (з ACK і повтором) і надсилає `BOOT_STARTUP`;
- `image` — необов’язковий образ `INICIMG1`; після старту першого етапу модуль
  передає його протоколом `IMG_START`/`IMG_DATA`/`IMG_END`, прошивка
  розпаковує образ у RAM адаптера й переходить на `entry`;
- `eeprom` — необов’язковий 512-байтний образ EEPROM (`iNIC_e2p.bin`); модуль
  передає його прошивці після завантаження образу, прошивка бере звідти MAC.

Другий етап з іншою базовою адресою:

```sh
make -C firmware BUILD_DIR=build/stage2 LOAD_ADDR=0x80200000 \
    FW_NAME=inic-open-s2
insmod /tmp/inic_dbg.ko firmware=/tmp/stage1.bin image=/tmp/stage2.img \
    eeprom=/lib/firmware/iNIC/RT3883/iNIC_e2p.bin
```

```sh
make -C driver KDIR=/шлях/до/linux-6.12.112
scp driver/inic_dbg.ko root@192.168.1.1:/tmp/
scp firmware/build/firmware.bootrom.bin root@192.168.1.1:/tmp/inic-open.bin
ssh root@192.168.1.1
# на роутері: перед insmod після користувацького reset через sysfs
[ -e /sys/class/gpio/gpio533 ] && echo 533 > /sys/class/gpio/unexport
ifconfig wlan up        # або: ip link set wlan up
insmod /tmp/inic_dbg.ko firmware=/tmp/inic-open.bin
# у dmesg: waiting for BOOT_NOTIFY -> uploaded 3408 bytes -> starting firmware
inicctl listen 1       # LOG від прошивки
inicctl hello          # name=inic-open, proto_version=1
inicctl wifi           # chipset/revision/MAC з EEPROM
inicctl wifi-init      # ініціалізація MAC/BBP/RF (init_status має бути 0)
inicctl channel 6      # вибір каналу (2.4 ГГц) або 36 (5 ГГц), 20 МГц
inicctl rd 0x10181000 16   # читання фізичної пам’яті iNIC
inicctl wr 0x100000 4 deadbeef   # запис фізичної пам’яті iNIC
inicctl ping тест      # PONG
```

Без параметра `firmware` модуль лише реєструє транспорт і не скидає iNIC.

Увага: одночасно з модулем не повинен бути завантажений вендорський
`rt3883_iNIC` (він теж слухає `wlan`). Перед тестами `wifi down` і `rmmod`.

## Сумісність із cfg80211

`driver/inic_cfg80211.inc` додає до `inic_dbg` інтерфейс cfg80211 для двох
радіо: `wlan0` (radio0, 5 ГГц) і `wlan1` (radio1, 2.4 ГГц). MLME лишається у
прошивці; драйвер лише перекладає nl80211 у команди `AP_*`, `STA_*`,
`STA_SCAN*` та `AP_DATA`/`STA_DATA`.

Для другого радіо (RT5392L) модуль приймає параметри `eeprom2` (EEPROM radio1)
і `mcu2` (прошивка MCU RT5392). Приклад завантаження:

```sh
insmod /tmp/inic_dbg.ko firmware=/tmp/inic-open.bin \
    eeprom=/lib/firmware/iNIC/RT3883/iNIC_e2p.bin \
    eeprom2=/lib/firmware/iNIC/RT3883/iNIC_e2p1.bin \
    mcu2=/tmp/rt5392_mcu.bin
```

Драйвер збирається проти backports `cfg80211` (OpenWrt 25.12) параметром
`BACKPORTS=...`; `cfg80211.ko` і `compat.ko` потрібно завантажити до
`inic_dbg.ko`. Перевірено на EasyBox:

- `iw dev wlan0 scan` і `iw dev wlan1 scan` повертають BSS;
- hostapd WPA2-PSK на `wlan1` (2.4 ГГц): AP-ENABLED, підключення ноутбука,
  DHCP 192.168.4.10, ping, `iw dev wlan1 station dump`;
- wpa_supplicant WPA2-PSK на `wlan1` до AP ноутбука (2.4 ГГц): connected,
  DHCP 10.42.0.x, ping.

Примітки: після `reboot` файли в `/tmp` зникають; `inic_dbg.ko` збирається
під ядро OpenWrt 25.12 і потребує `cfg80211` з backports 6.18.55.

## Завантажувач для експериментів

`tools/inic_boot.c` — користувацький помічник для протоколу Boot ROM:
смикання GPIO, прийом `BOOT_NOTIFY`, заливка образу, `BOOT_STARTUP`.

```sh
CC=mips-openwrt-linux-gcc
$CC -static -O2 -o inic_boot tools/inic_boot.c
# на роутері:
./inic_boot -i wlan -g 533 -t 3000             # тільки слухати BOOT_NOTIFY
./inic_boot -i wlan -g 533 -u -f /tmp/inic-open.bin
```

## Далі

1. HT/VHT; сканування інших каналів; драйвер Wi‑Fi на боці хоста.
2. Перевірка AP (power save, DTIM, таймаути) на 2.4 ГГц (RT5392L) на залізі.
3. Інтеграція в стандартний OpenWrt (`/etc/config/wireless`, netifd, LuCI).
