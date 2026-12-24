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
місцях; запис `{4, 0x50}` прибрано з `bbp_fix`. Для перевірки без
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
Перевірено на залізі, канал 6, обидві комбінації:

- AP на radio1 + STA на radio0 (до тієї ж мережі): `state` connected,
  `sta-data` -> `ap-status` `rx_data` росте, relay повертаеться хосту як
  `STA_DATA`; `ap-data` -> `sta-status` `rx_data` росте.
- AP на radio0 + STA на radio1: те саме; `sta-stop` + `sta-start` дає
  повторну асоціацію (`ap-status` `rx_mgmt` росте).

Що знадобилося:

- **TSF у режимі STA**: на RT5392 TSF не тікає, поки `BCN_TIME_CFG` не має
  TICKING | TSF_SYNC=INFRA (`inic_wifi53_tsf_start`). Без цього монотонний
  час прошивки стоїть і `inic_sta_tick` не пересилає probe/auth/assoc
  (клієнт міг застрягнути в стані assoc). Для radio0 TSF іде завжди;
  `inic_wifi_tsf_start` ставить такий самий режим і для нього.
- **RX_FILTER_CFG (0x1400) = 0** для RT5392: `inicctl wr 0xC0001400 00000000`
  потрібно і коли radio1 — AP (прийом unicast mgmt), і коли radio1 — STA
  (прийом beacon/auth/assoc response). Для radio0 не потрібно.
- AP і STA на одному радіо взаємовиключні: `sta_glue_start`/`ap_glue_start`
  зупиняють один одного (спільне кільце RX і канал).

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

## Ще не зроблено (RT5392L)

- Решта `rt2800_enable_radio`: MCU-команди, калібровки, `rt2800_init_bbp`
  частина з антенами (`rt2800_disable_unused_dac_adc`), TX power.
- BBP142/143 (`rt2800_init_freq_calibration`): не додані — див. вище.
- Решта вендорських значень, не звірених з mainline: `bbp_fix` 12,13,15,
  32..45 (AGC), 48,50,51,53,57,107,108,133,247; indirect 158/159 = 0xff;
  BBP1 = 0x50, BBP3 = 0x0c, BBP65/83 = 0x9a, BBP87 = 0x80, BBP61 = 0x01;
  RF59 не пишеться (лишається 0x07/0x8f). На роботу з одним клієнтом
  не впливають.
- `AP_DATA` вантажить лише до ~1000 байт кадру (обмеження `INIC_MAX_PAYLOAD`).
