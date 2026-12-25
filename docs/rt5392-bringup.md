# RT5392L (PCIe): звірка з mainline Linux

Еталон: `rt2800lib.c`, `rt2800pci.c`, `rt2800mmio.c`, `rt2800.h` з
torvalds/linux (функції `rt2800_load_firmware`, `rt2800_check_firmware`,
`rt2800mmio_init_registers`, `rt2800_init_registers`, `rt2800_init_bbp_53xx`,
`rt2800_init_rfcsr_5392`).

## Що звірено й збігається

- BBP-таблиця RT5392 (`r53_init_bbp`, усі константні записи).
- RFCSR-таблиця (58 значень) і порядок `rf_init_calibration(2)` -> таблиця ->
  `normal_mode_setup_5xxx` -> `led_open_drain_enable`.

## Головна причина: TLB C=3 замість C=2

`PBF_SYS_CTRL` READY не з'являвся, бо вікно PCIe було відображене в TLB з
атрибутом **C=3 (uncached accelerated, write-combining)**. Записи в PBF і
firmware RAM могли затримуватись або перевпорядковуватись. Після зміни на
**C=2 (strongly uncached)** у `tlb_map_pci_window()` MCU RT5392L стабільно
стартує: `init_status=0`, `bbp_version=0x76`, `rfcsr0=0x20`.

- Завантаження firmware тепер повторює mainline: без `WPDMA_RST_IDX` і
  `PBF=0xe1f/0xe00` перед копіюванням.
- `wifi_band_select()` більше не очищає `GPIO_MODE`; вендор також не змінює
  `GPIO_MODE` під час вибору діапазону.
- Додано DMA-кільця, TX/RX, hardware beacon і `GET_MAC` для RT5392.
  `ap-start` без поля `radio` вибирає radio1 для каналів 1..14 і radio0 для
  5 ГГц; явно радіо задається полем `radio` (див. `docs/protocol.md`).

Перевірено на залізі: обидва діапазони запускаються по черзі без перезавантаження
драйвера; 2.4 ГГц beacon рахується апаратно (`TX_STA_CNT0`), `ap-data` передає
рамку (лічильник TX успішний).

## Звірка BBP-значень з mainline

Вендорські значення в `r53_init_rfcsr`/`inic_wifi53_set_channel`/`bbp_fix`
зведено до mainline (`rt2800_init_bbp_53xx`, `rt2800_config_channel`):

- прибрано `r53_bbp_write(105, 0x1c)` із `set_channel` — лишається 105 = 0x3c
  з ініту;
- 86 = 0x00 (було 0x38);
- з `bbp_fix` прибрано `{69, 0x0d}`, `{70, 0x06}`, `{73, 0x10}` — лишаються
  69 = 0x12, 70 = 0x0a, 73 = 0x13 з ініту.

Перевірено на залізі: асоціація з ноутбука з першої спроби, дані в обидва боки
(ARP), BBP=`12/a/13/0/3c` після `ap-start`.

**BBP142/143 не додано.** Mainline (`rt2800_init_freq_calibration`) пише
BBP142 = 1, BBP143 = 57 (0x39) у кінці `rt2800_init_bbp_53xx`. Коли ці два
записи додати в кінець `r53_init_rfcsr` (після RF-таблиці), RX стає зовсім
глухим: скани й auth не приймаються, хоча beacon рахується. Прибирання цих
двох рядків повертає роботу. Живий запис 142 = 1 / 143 = 0x39 на працюючій
AP зв'язок не рве. Отже, важливе місце запису — треба пробувати в кінці
BBP-частини (перед RF-таблицею), як у mainline.

## Одночасна робота 5 і 2.4 ГГц

Прошивка тримає дві AP (`g_port[2]` у `main.c`): port 0 — radio0 (RT3883,
5 ГГц), port 1 — radio1 (RT5392L, 2.4 ГГц). Кожна має свої `inic_ap`, кільце
RX, TSF/TBTT, beacon і лічильники. Протокол отримав поле `radio`
(`docs/protocol.md`); `inicctl` — аргументи `radio0`/`radio1`.

Перевірено на залізі: `ap-start 36 open5` і `ap-start 6 open24` одночасно —
ноутбук бачить обидва beacon (`open5:36`, `open24:6`); асоціація на 2.4 ГГц
працює, поки 5 ГГц AP запущена (`ap-status` і `ap-status radio0` показують
свої станції); асоціація на 5 ГГц і `ap-data radio0` з ARP-запитом — клієнт
відповідає (`tx=1`, `rx_data` росте).

Примітка: `inic_wifi_band_select()` викликається обома радіо; на залізі після
`channel 6 1` (band switch на 2.4) 5 ГГц AP лишається видимою і приймає
probe (перевірено сканом), тобто перемикач не заважає одночасній роботі.

## Прив'язка клієнта на 2.4 ГГц і причина «глухого RX»

Клієнт (Intel 7265, `open24b`) підключається до AP на RT5392: auth (0xb0),
assoc (0x00), дані — усе проходить з першої спроби, `ap-status` показує
станцію в стані `assoc`. Працює на каналах 1 і 6.

Раніше unicast mgmt (auth) не доходив до RX-кільця, а на ch1 RX був зовсім
глухий (навіть beacon сусіда не чути), тоді як на ch6 broadcast probe і
ACK доставлялися. Причина — **BBP4 = 0x50**: вендорська послідовність
(`r53_init_rfcsr` і `bbp_fix` у `inic_wifi53_set_channel`) лишала
`BBP4_BANDWIDTH = 2` (40 МГц), тоді як наш AP працює в HT20 (20 МГц).
При 40 МГц базбенд декодував лише частину кадрів (CCK 1M broadcast), а на
ch1 RX не працював взагалі.

Виправлення: BBP4 = **0x40** (`MAC_IF_CTRL = 1`, `BANDWIDTH = 0`) в обох
місцях; запис `{4, 0x50}` прибрано з `bbp_fix`. Пізніше додано HT40
(`ht40`/`ht40-` у `ap-start`): перевірено на 2.4 ГГц (канал 6, WPA2,
135 Мбіт/с, ping 10/10) і 5 ГГц (канал 36, WPA3, так само). Для перевірки без
перезавантаження BBP пишеться напряму через `BBP_CSR_CFG` (0x101c):
`0x20000 | (reg << 8) | val`, потім чекати скидання біту BUSY (0x20000).
Агент MCU `H2M_BBP_AGENT` (0x7028) через UART для живих записів не працює
(читання повертає 0).

Ще одне: `RXWI` W3 у кільці — це прапорці `RXD_W3_*` з `rt2800mmio.h`:
`0x10` UNICAST_TO_ME, `0x40` BROADCAST, `0x80` MY_BSS, `0x100` CRC_ERROR,
`0x4000` L2PAD. `UNICAST_TO_ME_MASK` (0x100c біти 23:16) на RT5392 не
тримається (читається 0) — це нормально, на прийом не впливає.

## Режим клієнта (STA) на 2.4 ГГц

`firmware/src/sta.c` + STA-порти в `main.c` (протокол — `docs/protocol.md`).
Перевірено на залізі, канал 6:

- AP на radio1 + STA на radio0 (до тієї ж мережі): `state` connected,
  `sta-data` -> `ap-status` `rx_data` росте, relay повертаеться хосту як
  `STA_DATA`; `ap-data` -> `sta-status` `rx_data` росте.
- AP на radio0 + STA на radio1: те саме.
- STA на radio1 проти зовнішнього AP на ноутбуці (Intel 7265, відкрита
  `open24hot`, канал 6): connected, `rx_mgmt` росте, `sta-data` доходить
  до ноутбука (з'являється його ARP-запис), вхідні дані з ноутбука
  рахуються в `rx_data`.
- `sta-stop` + `sta-start` на radio1 (навіть після кількох секунд паузи)
  дає нову асоціацію без перезавантаження прошивки.
- WPA2-PSK (CCMP), пароль у `STA_START`: ноутбук як AP (`wpa24`, канал 6,
  чистий WPA2-PSK, group/pairwise CCMP), STA на radio1 — `state` connected,
  `wpa` ready, `eapol_tx` 2, `eapol_rx` 3; AP: `EAPOL-4WAY-HS-COMPLETED`.
  ARP-запит STA до AP доходить (AP вивчає запис), ARP-відповідь і ICMP
  echo request з AP доходять до хоста (`rx_data` росте, `dropped` 0).
  Групові кадри від AP розшифровуються GTK; TX завжди pairwise.
- Зміна каналу AP: STA на ch6, AP переводять на ch1 — після ~2 с без
  beacon `state` стає `scan` (`last_reason`=`0xff000000`, BSSID збережено),
  STA перебирає канали (200 мс на канал, probe на кожному) і сама
  підключається на ch1 (`connected`, `wpa`=ready, `eapol_tx` 4, `eapol_rx` 6).
  Потім AP повертають на ch6 — STA так само переходить на ch6 і
  перепідключається (`eapol_tx` 6, `eapol_rx` 9, `dropped`=0), ARP після
  міграції доходить. Тобто BSSID не забувається, поки не буде нового
  `STA_START`.

Що знадобилося для WPA2:

- **PBKDF2 на MIPS**: перша версія SHA-1 давала ~15 с на 4096 ітерацій
  (прошивка працює без кешів, кожне звернення до стека повільне). Після
  розгортання 80 раундів SHA-1, 16-словного вікна та попередньо
  обчислених HMAC-станів (плюс `-O3 -funroll-loops` для `crypto.o`) — близько 2 с.
- **Ключ для TX**: усі ToDS кадри клієнта, включно з broadcast, шифруються
  pairwise ключем (addr1 — BSSID); якщо взяти GTK для broadcast, AP кадр
  не приймає. RX групових кадрів від AP — навпаки, GTK.
- **Пароль у запиті**: `STA_START` розширено полями `pass_len`/`pass`
  (112 байт); старі 44-байтні запити без пароля означають відкриту
  мережу. У статусі додано поля WPA/EAPOL і `last_status`/`last_reason`
  (код відповіді асоціації та причина deauth/disassoc).

Що знадобилося:

- **TSF у режимі STA**: на RT5392 TSF не тікає, поки `BCN_TIME_CFG` не має
  TICKING | TSF_SYNC=INFRA (`inic_wifi53_tsf_start`). Без цього монотонний
  час прошивки стоїть і `inic_sta_tick` не пересилає probe/auth/assoc
  (клієнт міг застрягнути в стані assoc). Для radio0 TSF іде завжди;
  `inic_wifi_tsf_start` ставить такий самий режим і для нього.
- **Кільце RX заповнюється, коли радіо простоює**: на RT5392 кільце має
  лише 8 дескрипторів. Поки AP і STA на радіо зупинені, прошивка тепер
  усе одно спорожняє кільце (`ap_poll` у `main.c`), інакше через кілька
  секунд воно переповнюється, RX стає глухим і наступний
  `STA_START`/`AP_START` не бачить кадрів до перезавантаження прошивки.
  Раніше як обхідний шлях писали `RX_FILTER_CFG (0x1400) = 0`; це не
  потрібно: після `wifi-init` там `0x00015f9f`, і RX працює.
- AP і STA на одному радіо взаємовиключні: `sta_glue_start`/`ap_glue_start`
  зупиняють один одного (спільне кільце RX і канал).

Що знадобилося для WPA3 (SAE + PMF):

- **Швидкість P-256 без кешів**: три множення точки (commit + derive)
  займали близько 5 с, і wpa_supplicant не встигав до таймауту
  автентифікації (повторні commit не давали завершити SAE). `crypto.o`
  тепер збирається з `-O3 -funroll-loops`, а `inic_ap` виконує
  `inic_sae_derive` лише після отримання SAE confirm (у відповідь на
  commit — лише `inic_sae_start`). Повторний commit з тими самими полями
  отримує ту саму відповідь AP без нового random.
- **EAPOL-Key descriptor version**: для SAE wpa_supplicant 2.10 вимагає
  version 0 (AKM-defined), а не 3; MIC при цьому AES-128-CMAC (16 байт).
- **SAE confirm і 4-way**: після виправлення version 0 у всіх перевірках
  (зокрема в `ap_eapol_rx`) handshake проходить; перевірено на EasyBox
  5 ГГц (канал 36) з ноутбуком Intel 7265: SAE, 4-way, DHCP, ping 10/10,
  group rekey кожні 10 с з новим IGTK. З HT40 (`ht40`) — також SAE, DHCP,
  ping 10/10, `dropped: 0`.

Power save на залізі (5 ГГц, HT40, телефон Motorola Android 16): AP
виставляє TIM для станції в PS (перевірено читанням beacon-пам'яті:
байт bitmap = `0x04` для AID 2) і віддає затримані кадри, коли станція
надсилає QoS Null з PM=0. Телефон періодично (кожні ~200 мс) надсилає пару
QoS Null PM=0/PM=1 і не використовує PS-Poll; тому ping до/від телефону
має затримку до ~200 мс при 0% втрат — це power save телефону, не AP.
Порівняння на залізі (Motorola Android 16): на 2.4 ГГц HT20 (без WMM-елемента)
ping 8–50 мс, а на HT40 (з WMM) — стрибки до ~200–500 мс; зміна інтервалу
beacon (50 замість 100 TU) нічого не міняє. WMM-режим вмикає у телефоні
такий power save.

## Завантаження MCU-прошивки (`r53_load_firmware`)

Тепер повторює mainline крок у крок: AUTOWAKEUP_CFG = 0; очікування MAC_CSR0;
AUX_CTRL (PCIe clock/wake); PWR_PIN_CFG = 2; вимкнення WPDMA; PBF_SYS_CTRL =
HOST_RAM_WRITE; копіювання 8 КБ; PBF_SYS_CTRL = 0, потім 1; H2M_BBP_AGENT і
H2M_MAILBOX_CSR = 0; очікування PBF ready; повторне вимкнення WPDMA; H2M = 0;
пауза.

Що змінилося відносно попередньої версії:

- **WPDMA_RST_IDX / PBF = 0xe1f, 0xe00**: прибрані з завантаження firmware;
  тепер завантаження повторює mainline. Ці записи лишилися в `r53_init_mac`, як
  у `rt2800mmio_init_registers`.
- **H2M_BBP_AGENT/H2M_MAILBOX_CSR** пишуться двічі, як у mainline: одразу
  після старту MCU і після очікування готовності.
- **Перевірка CRC** образу (`firmware/src/wifi53_fw.h`): розмір 8192 байти, у
  двох останніх байтах CRC-16 (CCITT, дзеркальний, init `0xffff`) у
  little-endian. При невідповідності `inic_wifi53_init` повертає `-7`. Так
  відсікається покручений або не той файл (наприклад, при частковому обміні).

## Ініціалізація MAC-регістрів (раніше її не було)

Після запуску MCU `inic_wifi53_init` робила лише BBP/RF ініт. Тепер після
`r53_init_mac` виконується решта `rt2800_init_registers` для RT5392 PCIe:
36 записів `{регістр, маска, значення}` (TX_SW_CFG, PROT_CFG, TX_RTS_CFG,
XIFS_TIME_CFG, EXP_ACK_TIME, US_CYC_CNT, RX_FILTER_CFG тощо), очищення ключів,
WCID/IV-таблиць, пам'яті beacon і лічильників статистики.

Таблиця **згенерована** з mainline скриптом `tools/gen_rt2800_mac_table.py`,
який "виконує" пряму частину функції для RT5392/PCIe, розв'язуючи умови для
чипа та шини:

```sh
git clone --depth 1 https://github.com/torvalds/linux
tools/gen_rt2800_mac_table.py linux/drivers/net/wireless/ralink/rt2x00 \
    > firmware/src/rt5392_mac_table.h
```

Host-тест `tests/test_wifi53.c` перевіряє значення, пораховані вручну за
масками `rt2800.h`, збереження бітів поза маскою (RMW), адреси beacon-слотів
(вони нелінійні: `0x7800..0x7e00`, `0x7200`, `0x7400`, `0x5dc0`, `0x5bc0`) і
CRC на незалежному еталоні.

## Відкрита MCU-прошивка (заміна `rt2860.bin`)

`firmware/mcu/rt5392_mcu.asm` — мінімальна відкрита 8051-прошивка для MCU
RT5392. Її збирає `tools/build_rt5392_mcu.py` у 8 КіБ образ з CRC-16 у двох
останніх байтах, як очікує `r53_load_firmware` і `wifi53_fw_crc_ok`:

```sh
python3 tools/build_rt5392_mcu.py firmware/mcu/rt5392_mcu.asm build/rt5392_mcu.bin
inicctl fw2 build/rt5392_mcu.bin   # на пристрої, замість /lib/firmware/rt2860.bin
```

Прошивка робить лише те, що потрібно нашій host-стороні:

- виставляє `PBF_SYS_CTRL` READY (0x80) і два MCU-регістри 0x0418/0x041a,
  як вендорський boot-шлях;
- обслуговує BBP agent: переносить `H2M_BBP_AGENT` (0x7028..0x702a) у
  `BBP_CSR_CFG` (0x101c..0x101e), чекає BUSY і повертає всі три байти назад;
- відповідає на команди mailbox 0x72 (boot), 0x30 (sleep), 0x31 (wakeup),
  0x80 (BBP agent): записує токен у вільний слот `H2M_MAILBOX_CID` і нуль у
  `H2M_MAILBOX_STATUS`, потім звільняє owner-байт 0x7013.

Не реалізовано: вендорські калібрування RF, стан живлення sleep/wakeup,
таймери й переривання MCU. Калібрувальні значення BBP/RF задає host-прошивка.
EEPROM `iNIC_e2p1.bin` все одно потрібен: це дані конкретної плати.

Перевірено на EasyBox з host-прошивкою fw10: `wifi-init 1` повертає
`init_status: 0`, `bbp_version: 0x76`; `channel 6 1` повертає ті самі
`rfcsr*/bbp*` значення, що й вендорський `rt2860.bin` (0xf3/0x07, bbp66=0x30,
bbp3=0x0c, bbp4=0x40, bbp105=0x3c). Дамп регістрів 0x0400..0x04ff,
0x0500..0x05ff і 0x0100..0x012f після `ap-start` збігається з вендорським
`rt2860.bin` (різниця лише в PBF-лічильниках).

AP-режим на radio1 має вбудований мінімальний DHCPv4-сервер у `ap.c`:
підмережа `192.168.4.0/24`, шлюз/DNS `192.168.4.1`, адреси станцій
`192.168.4.10..17` (за слотом станції). AP також відповідає на ARP-запити
та ICMP echo (ping) для `192.168.4.1`. Перевірено на залізі: телефон бачить
AP `openmcu` (канал 6), асоціюється, отримує IP через DHCP і успішно пінгує
шлюз `192.168.4.1`. Той самий тест повторено на EasyBox з OpenWrt 25.12.6
(ядро 6.12.112): драйвер `inic_dbg` перезібрано під 6.12, клієнт отримав
`192.168.4.10`, ping 10/10, AP `openmcu` працює на каналі 6.

Мережевий тракт з відкритою MCU-прошивкою перевірено на залізі: STA на
radio1 проти AP ноутбука `wpa24` (канал 6, WPA2-PSK/CCMP): `sta-status`
показує `connected`, `wpa: 1 (ready)`, `eapol_tx: 2`, `eapol_rx: 3`, DHCP
отримав `10.42.0.250`; після `ifconfig inicsta0 10.42.0.250 netmask
255.255.255.0 up` і маршруту через `10.42.0.1` `ping -c 10` до 10.42.0.1
повернув 10/10 пакетів. Тобто відкрита MCU-прошивка замінює `rt2860.bin`
і на TX/RX.

WPA2-PSK/CCMP на AP перевірено на EasyBox з OpenWrt 25.12.6 (ядро
6.12.112, `inic_dbg` під 6.12): `ap-start 6 openmcu pass <пароль>` на
radio1, ноутбук (Intel 7265) підключився через WPA2-PSK, AP показав
`wpa: 1`, `eapol_tx: 2`, `eapol_rx: 2`, станція отримала `192.168.4.10/24`
через DHCP, `ping -c 10 192.168.4.1` — 10/10 (avg ~32 мс).

Груповий rekey і power save перевірено там само: `ap-start 6 openmcu pass
<пароль> rekey 10` — кожні 10 с `eapol_tx` і `eapol_rx` зростали на 1
(group message 1/2), ping 10/10 до і після rekey, `dropped`=0; з
`wifi.powersave 3` (enable) ноутбук теж підключився і дав ping 10/10 до і
після rekey. `gtk_replay` стартує вище за pairwise replay counter, інакше
wpa_supplicant відкидає group message 1 як старий. EAPOL для станції з
PS-бітом буферизується в її PS-черзі (інакше ретраї group message 1 без
відповіді); після цього rekey на 5 ГГц (radio0, WPA2, канал 36, rekey 10 с)
давав +1 `eapol_tx` і +1 `eapol_rx` кожні 10 с, ping 10/10 до і після rekey,
`dropped`=0. Довгий прогін: 6 хв ping щосекунди на 5 ГГц WPA2 з rekey 10 с —
360/360 пакетів, `eapol_tx`=`eapol_rx`=45, `dropped`=0.

## Ще не зроблено (RT5392L)

- Решта `rt2800_enable_radio`: MCU-команди, калібровки, `rt2800_init_bbp`
  частина з антенами (`rt2800_disable_unused_dac_adc`), TX power.
- BBP142/143 (`rt2800_init_freq_calibration`): не додані — див. вище.
- Решта вендорських значень, не звірених з mainline: `bbp_fix` 12,13,15,
  32..45 (AGC), 48,50,51,53,57,107,108,133,247; indirect 158/159 = 0xff;
  BBP1 = 0x50, BBP3 = 0x0c, BBP65/83 = 0x9a, BBP87 = 0x80, BBP61 = 0x01;
  RF59 не пишеться (лишається 0x07/0x8f). На роботу з одним клієнтом
  не впливають.
- `AP_DATA` вантажить до 1532 байт кадру (обмеження `INIC_MAX_PAYLOAD = 1536`); цього достатньо для MTU 1500.
