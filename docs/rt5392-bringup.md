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
  `ap-start` автоматично вибирає radio1 для каналів 1..14 і radio0 для 5 ГГц.

Перевірено на залізі: обидва діапазони запускаються по черзі без перезавантаження
драйвера; 2.4 ГГц beacon рахується апаратно (`TX_STA_CNT0`), `ap-data` передає
рамку (лічильник TX успішний). Прив'язка зовнішнього клієнта по повітрю ще не
перевірена. Робочий стан повернуто: 5 ГГц AP, канал 36, SSID `OpenWrt`.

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

- Прив'язка зовнішнього клієнта (auth/assoc/data) по повітрю на 2.4 ГГц.
- Решта `rt2800_enable_radio`: MCU-команди, калібровки, `rt2800_init_bbp`
  частина з антенами (`rt2800_disable_unused_dac_adc`), TX power.
- Одночасна робота AP на обох діапазонах (зараз один AP вибирається за каналом).
