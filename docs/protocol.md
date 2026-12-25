# Протокол налагодження iNIC

Кадри передаються в Ethernet-пакетах з EtherType `0x88B5`. Усі поля
little-endian. Після Ethernet-заголовка йде `struct inic_frame_hdr` (20 байт)
і payload довжиною `len`.

```c
struct inic_frame_hdr {
    u32 magic;     // 0x494E4943 = "INIC"
    u8  version;   // 1
    u8  type;      // INIC_MSG_*
    u16 flags;     // INIC_F_*
    u32 seq;       // номер запиту, відповідь повторює його
    u32 len;       // довжина payload
    u32 crc32;     // CRC32 payload
};
```

Прапорці:

| Прапорець | Значення |
| --- | --- |
| `INIC_F_REQ` | запит від драйвера |
| `INIC_F_RSP` | відповідь прошивки |
| `INIC_F_ACK` | підтвердження |
| `INIC_F_ERR` | помилка |

Типи повідомлень:

| Тип | Напрямок | Payload |
| --- | --- | --- |
| `HELLO` (1) | драйвер → прошивка / відповідь | `struct inic_hello` |
| `PING` (2) | драйвер → прошивка | довільні байти |
| `PONG` (3) | прошивка → драйвер | ті самі байти |
| `LOG` (4) | прошивка → драйвер | текст логу |
| `MEM_READ` (5) | драйвер → прошивка | `struct inic_mem_req`, відповідь — дані |
| `MEM_WRITE` (6) | драйвер → прошивка | `struct inic_mem_req` + дані |
| `RESET` (7) | драйвер → прошивка | немає (поки не реалізовано) |
| `IMG_START` (8) | драйвер → прошивка | `struct inic_img_start` |
| `IMG_DATA` (9) | драйвер → прошивка | `struct inic_img_chunk` + дані |
| `IMG_END` (10) | драйвер → прошивка | немає |
| `WIFI_INFO` (11) | драйвер → прошивка | немає |
| `EEPROM` (12) | драйвер → прошивка | 512 байт EEPROM iNIC |
| `WIFI_INIT` (13) | драйвер → прошивка | немає |
| `WIFI_CHANNEL` (14) | драйвер → прошивка | `struct inic_wifi_channel_req` |

`HELLO` повертає:

```c
struct inic_hello {
    u8  name[16];      // ім'я прошивки, нуль-терміноване
    u32 proto_version; // 1
    u32 features;      // INIC_FEAT_*
};
```

## Другий етап завантаження (IMG_*)

Прошивка першого етапу може прийняти образ `INICIMG1`, розпакувати його
в RAM адаптера та перейти на адресу `entry`.

1. `IMG_START`: payload — `struct inic_img_start { u32 total_len; }`.
   Відповідь — `struct inic_img_start_rsp { u32 total_len; u32 max_len; s32 status; }`.
2. `IMG_DATA`: payload — `struct inic_img_chunk { u32 offset; u32 len; }`,
   далі `len` байтів даних (не більше `INIC_MAX_PAYLOAD - 8`).
   Відповідь — `struct inic_img_ack { u32 offset; u32 len; s32 status; }`.
   Повтор уже прийнятого блоку дозволений.
3. `IMG_END`: payload відсутній. Прошивка перевіряє `INICIMG1`,
   розпаковує образ у `load_addr` (діапазон `INIC_IMG_LOAD_MIN`..`INIC_IMG_LOAD_MAX`)
   і відповідає `struct inic_img_result`:

```c
struct inic_img_result {
    s32 status;
    u32 entry;
    u32 load_addr;
    u32 raw_size;
    u32 raw_crc32;
};
```

Якщо `status == 0`, прошивка після відправки відповіді переходить на `entry`.
Буфер першого етапу вміщує `INIC_IMG_STAGE_MAX` (128 КіБ) стисненого образу.

`MEM_READ`/`MEM_WRITE` працюють із фізичними адресами iNIC (доступ через
некешовану KSEG1). `len` для читання — 1..`INIC_MAX_PAYLOAD`.

## Wi-Fi обладнання

`WIFI_INFO` і `WIFI_INIT` повертають `struct inic_wifi_info` (68 байтів):

```c
struct inic_wifi_info {
    u32 chipset;       // MAC_CSR0 >> 16
    u32 revision;      // MAC_CSR0 & 0xffff
    u32 mac_csr0;      // MAC_CSR0 (0x10181000)
    u32 mac_sys_ctrl;  // MAC_SYS_CTRL (0x10181004)
    u8  mac[8];        // MAC з EEPROM (зсув 4), останні 2 байти нулі
    u32 eeprom_loaded; // 1, якщо EEPROM завантажено з хоста
    u32 bbp_version;   // BBP регістр 0 після WIFI_INIT
    u32 rf_type;       // 0x3853 (RF3853 для RT3883)
    u32 rfcsr0;        // RFCSR 0 після WIFI_INIT
    u32 rfcsr1;        // RFCSR 1 після WIFI_INIT
    s32 init_status;   // результат останнього WIFI_INIT (0 = успіх, -100 = не запускався)
    u32 mac_status;    // MAC_STATUS_CFG (0x10181200) після WIFI_INIT
    u32 channel;       // поточний канал (0 = не встановлено)
    u32 rfcsr8;        // RFCSR 8 після вибору каналу
    u32 rfcsr9;        // RFCSR 9 після вибору каналу
    u32 bbp66;         // BBP 66 після вибору каналу
};
```

`WIFI_INIT` (13) виконує початкову ініціалізацію Wi-Fi ядра RT3883 за
послідовністю mainline `rt2800soc`/`rt2800lib`:

1. скидання WPDMA і MAC (`MAC_SYS_CTRL` = RESET_CSR | RESET_BBP);
2. очікування готовності BBP/RF (`MAC_STATUS_CFG`) і BBP (регістр 0);
3. повна таблиця MAC `rt2800_init_registers` для RT3883 (швидкості, фільтри,
   таймери, TX/RX конфігурація, очищення ключів, WCID, IV і беконів,
   `US_CYC_CNT` з частоти шини RT3883 у `SYSCFG0`);
4. таблиці BBP для RT3883 (`wifi_init_bbp_3883`);
5. таблиці RFCSR для RF3853 (`wifi_init_rfcsr_3883`, ECO 5);
6. увімкнення TX і RX у `MAC_SYS_CTRL`.

Поля регістрів і маски взяті з `rt2800.h`; вони зібрані в
`firmware/src/rt2800_regs.h`.

Якщо `init_status != 0`, відповідь має прапорець `INIC_F_ERR`. На EasyBox
перевірено: `init_status = 0`, `mac_sys_ctrl = 0x0000000c`, `bbp_version = 0x80`,
`rfcsr0 = 0xe3`, `rfcsr1 = 0x03`; читання BBP4/137/148 і RFCSR32/33 після
ініціалізації повертає записані значення (`0x50`, `0x0f`, `0xc8`, `0xd8`, `0x32`).
Також звірено MAC-регістри: `RX_FILTER_CFG = 0x0001bf97`,
`LEGACY_BASIC_RATE = 0x13f`, `HT_BASIC_RATE = 0x8003`, `TX_SW_CFG0 = 0x402`,
`TX_TXBF_CFG_0 = 0x8000fc21`, `TXOP_HLDR_ET = 2`,
`TX_FBK_CFG_3S_0 = 0x12111008`, `EXP_ACK_TIME = 0x002400ca`, `TX_RTS_CFG`
містить `RTS_THRES = 2353`, `TXOP_CTRL_CFG = 0x583f`, `US_CYC_CNT = 0x7d`
(125 МГц; `SYSCFG0 = 0x2334`, CPU 500 МГц, без DDR2), лічильники
`RX_STA_CNT0..2` після ініціалізації нульові.


## Вибір каналу (`WIFI_CHANNEL`, 14)

Payload запиту — `struct inic_wifi_channel_req { u32 channel; }`.
Відповідь — `struct inic_wifi_channel_rsp`:

```c
struct inic_wifi_channel_rsp {
    s32 status;   // 0 = успіх, -1 = Wi-Fi не ініціалізовано,
                  // -2 = невідомий канал, -3 = немає EEPROM
    u32 channel;
    u32 rfcsr8;
    u32 rfcsr9;
    u32 rfcsr1;
    u32 bbp66;
};
```

`WIFI_CHANNEL` виконує налаштування каналу RF3853 (20 МГц; `ht40`/`ht40-` —
40 МГц) за послідовністю mainline `rt2800_config_channel_rf3853`:
таблиця `rf_vals_3853` (RFCSR8 = `rf1`, RFCSR9 = `rf3`), BBP-коригування
RT3883 (66/69/70/73/62/63/64), RFCSR 1/6/8/9/11/12/13/30/31/32/34/36/39/44/45
/49/50/51/52/53/54/55/57, попередня калібровка частоти
(`EEPROM_FREQ_OFFSET`, RFCSR17), потужність TX і LNA з EEPROM
(`TXPOWER_BG1/2`, `EXT_TXPOWER_BG3`, `TXPOWER_A1/2`, `EXT_TXPOWER_A3`,
`LNA`, `EXT_LNA2`), `TX_BAND_CFG`, `TX_PIN_CFG`, BBP 105/66/4/3 і очищення
лічильників зайнятості каналу. Кількість TX/RX ланцюгів береться з
`EEPROM_NIC_CONF0` (`TXPATH`/`RXPATH`).

На EasyBox перевірено: `channel 6` → `rfcsr8 = 0xf3`, `rfcsr9 = 0x07`,
`bbp66 = 0x38`; `channel 36` → `0x56`, `0x04`, `0x30`; `channel 1` →
`0xf1`, `0x02`, `0x38`; `channel 149` → `0x5f`, `0x09`, `0x30`;
`TX_BAND_CFG = 0x2` (діапазон A), `TX_PIN_CFG = 0x31050f05`;
невідомий канал 200 → `status = -2` з прапорцем `INIC_F_ERR`.

Прошивка читає регістри Wi-Fi MAC за фізичною адресою `0x10180000` через
некешовану область KSEG1. На платі iNIC власний EEPROM не запрограмований
(регіон `0x1F040000` нульовий), тому 512-байтний образ EEPROM передає
драйвер повідомленням `EEPROM`. Прошивка зберігає його в RAM і бере MAC
із нього.

## Точка доступу (AP)

Прошивка містить мінімальну 802.11 AP (`firmware/src/ap.c`): відкрита
автентифікація, асоціація, probe response, апаратні beacon-кадри та міст між
802.11 і Ethernet. Шар не звертається до регістрів напряму, лише формує й
розбирає кадри, тому його перевіряє host-тест `tests/test_ap.c`.

| Тип | Значення | Запит | Відповідь |
|-----|----------|-------|-----------|
| `AP_START`  | 17 | `inic_ap_start_req` (52, 120 або 124 байти) | `inic_ap_start_rsp` |
| `AP_STOP`   | 18 | `u32 radio` (порожній = усі) | порожня |
| `AP_STATUS` | 19 | `u32 radio` (порожній = поточний) | `inic_ap_status_hdr` + `nsta` x `inic_ap_sta_info` |
| `AP_DATA`   | 20 | `u32 radio` + Ethernet-кадр у повітря | `s32 status` |

```c
struct inic_ap_start_req {      /* всі поля little-endian */
    u32 channel;                /* 1..14 (2.4 ГГц) або 36.. (5 ГГц) */
    u32 beacon_int;             /* TU по 1024 мкс; 0 = 100; 20..1000 */
    u32 flags;                  /* INIC_AP_F_HIDDEN = 1, WPA3 = 2, HT40 = 4, HT40_MINUS = 8 */
    u32 ssid_len;               /* 1..32 */
    u8  ssid[32];
    u32 radio;                  /* 0 = radio0, 1 = radio1, 0xffffffff = авто */
    u32 pass_len;               /* 0 = відкрита мережа, інакше 8..63 */
    u8  pass[64];               /* пароль WPA2-PSK/WPA3; решта байтів нулі */
    u32 rekey_sec;              /* період групового rekey, с; 0 = 3600 */
};
struct inic_ap_start_rsp { s32 status; u32 channel; u8 bssid[8]; u32 beacon_int; };
struct inic_ap_status_hdr {     /* зміщення: 0 running, 4 channel, 8 bssid[8], */
    u32 running, channel;       /* 16 beacon_int, 20 nsta, 24 rx_mgmt, 28 rx_data, */
    u8  bssid[8];               /* 32 tx_data, 36 dropped, 40 wpa, 44 eapol_tx, */
    u32 beacon_int, nsta, rx_mgmt, rx_data, tx_data, dropped; /* 48 eapol_rx */
    u32 wpa, eapol_tx, eapol_rx;
};
struct inic_ap_sta_info { u8 mac[6]; u16 aid; u32 state; u32 rx_frames; u32 tx_frames; };
```

`AP_START` з `INIC_AP_F_PMK` (0x10) приймає 32-байтовий PMK у полі `pass`
(без пароля); `INIC_AP_F_WPA3` (0x02) приймає пароль SAE. Це використовує
cfg80211/hostapd. `STA_START` з `INIC_STA_F_PMK` так само приймає PMK.

Коди `status` для `AP_START`: `-2` неправильний параметр, `-3` канал
відхилено радіо, `-4` не вдалося встановити beacon, `-5` у прошивку ще не
завантажено EEPROM (звідти береться MAC/BSSID). `AP_DATA`: `-1` AP не запущена,
`-2` некоректний кадр, `-3` невідома станція, `-4` помилка передачі.

Кадри `AP_DATA` у напрямку адаптер -> хост приходять без запиту
(`INIC_F_RSP`, `seq = 0`, як `LOG`) і містять `u32 radio` + Ethernet-кадр від
асоційованої станції. `INIC_MAX_PAYLOAD = 1536`, тому кадр має бути не більший
за 1532 байти (разом із полем radio). Цього достатньо для MTU 1500
(1514-байтний Ethernet-кадр); драйвер ставить MTU netdev станції `inicsta0`
рівним 1500 байтам.

Радіо: **radio0** — RT3883/RF3853 (5 ГГц), **radio1** — RT5392L (2.4 ГГц).
Обидві можуть працювати одночасно: кожна має власну AP (свій BSSID, станції,
лічильники). Порожній або `INIC_AP_RADIO_AUTO` (`0xffffffff`) вибирає радіо:
`AP_START` — за каналом (1..14 -> radio1), решта команд — ту AP, яку запустили
останньою. Щоб керувати радіо явно, `inicctl` приймає аргумент `radio0` або
`radio1`. `AP_START` з 52-байтовим запитом (без полів `pass_len`/`pass`)
досі відкриває відкриту мережу, а з 120-байтовим запитом і `pass_len` 8..63 —
мережу WPA2-PSK (CCMP). Прапорець `INIC_AP_F_WPA3` (`wpa3` у `inicctl`)
перемикає AP на WPA3-Personal (SAE + обов'язковий PMF, CCMP); пароль тоді
обов'язковий. Необов'язкове поле `rekey_sec` (124-байтовий запит) задає
період групового rekey у секундах (0 = 3600, максимум 86400).
Прапорці `INIC_AP_F_HT40`/`INIC_AP_F_HT40_MINUS` (`ht40`/`ht40-` у `inicctl`)
вмикають 40 МГц (додатковий канал +4 або −4): HT Capabilities/Operation IE,
WMM Parameter Element (QoS Info = 0, без U-APSD), QoS Data і HT MCS7 для
даних.

Порядок запуску: `EEPROM` (MAC) -> `WIFI_INIT` -> `AP_START`. `AP_START` сам
викликає вибір каналу. Поки AP запущена, прошивка сама вичитує кільце RX, тож
`WIFI_RX` більше не підходить для ручного читання кадрів.

```sh
inicctl wifi-init
inicctl ap-start 6 mynet            # 2.4 ГГц (radio1), SSID "mynet"
inicctl ap-start 36 mynet hidden 200  # 5 ГГц (radio0), прихований SSID, 200 TU
inicctl ap-start 6 mynet pass secret123  # WPA2-PSK/CCMP, пароль 8..63 байти
inicctl ap-start 6 mynet pass secret123 rekey 300  # груповий rekey кожні 300 с
inicctl ap-start 36 mynet wpa3 pass secret123 radio0 rekey 300  # WPA3-Personal (SAE)
inicctl ap-start 6 mynet pass secret123 ht40  # WPA2-PSK, HT40 (додатковий канал +4)
inicctl ap-status                   # AP, яку запустили останньою
inicctl ap-status radio0            # явно 5 ГГц
inicctl ap-data radio1 <hex_eth_frame>  # Ethernet-кадр у повітря через 2.4 ГГц
inicctl listen 10                   # кадри AP_DATA від станцій (з номером радіо)
inicctl ap-stop radio0              # зупинити лише 5 ГГц
inicctl ap-stop                     # зупинити обидві AP
```

### Що реалізовано

- Beacon (SSID, швидкості, DS Parameter Set, TIM, ERP) через апаратний
  TBTT-таймер: шаблон лежить у beacon-пам'яті MAC (`inic_wifi_beacon_set`,
  за `rt2800_write_beacon`/`rt2800_config_intf`).
- Probe request -> probe response (прихована мережа відповідає лише на
  запит із точним SSID).
- Open System authentication, (re)association з AID, перевірка SSID і
  швидкостей; deauth/disassoc від станції.
- Клас 2/3: кадр від неавтентифікованої/неасоційованої станції викликає
  deauth з причиною 6/7.
- Дані ToDS -> Ethernet (LLC/SNAP), Ethernet -> FromDS; пересилання між
  станціями всередині BSS без участі хоста; broadcast іде і хосту, і в ефір.
- Power save: станція з PM-бітом у даних (зокрема null data) переходить у
  PS; unicast для неї буферизується (до 4 кадрів на станцію), її AID
  виставляється в TIM beacon. На PS-Poll прошивка віддає один кадр; якщо є
  ще, ставить More Data. Після PM=0 буферизовані кадри надсилаються одразу.
- Group-трафік (broadcast/multicast) для DTIM: поки хоч одна станція в PS,
  group-кадри ставляться в чергу (до 4 кадрів), а в TIM виставляється біт
  group-трафіку. Прошивка стежить за апаратним `TBTT_TIMER` і одразу після
  beacon відправляє ці кадри (`inic_ap_dtim`). Якщо станцій у PS немає,
  group-кадри йдуть одразу.
- Таймаути станцій: `inic_ap_tick` отримує монотонний час у мікросекундах
  (у прошивці — з дельт TSF, бо TSF скидається при перезаписі шаблону
  beacon). Станція, від якої 300 с немає кадрів, видаляється; асоційованій
  надсилається deauth з причиною 4 (inactivity).
- Таблиця на 16 станцій; коли вона заповнена, витісняється найдавніша
  станція, що лише автентифікувалась. Асоційовані ніколи не витісняються.
- WPA2-PSK (CCMP): якщо в `AP_START` є пароль, beacon/probe/assoc несуть
  Privacy bit і RSN IE (group CCMP, pairwise CCMP, AKM PSK). Асоціація без
  RSN IE відхиляється зі статусом 40. Після асоціації AP надсилає
  EAPOL-Key message 1, перевіряє message 2 (MIC, SNonce), обчислює PTK,
  надсилає message 3 з GTK (KDE 00-0f-ac:1, AES key wrap) і чекає
  message 4. Дані шифруються программно (CCMP у `crypto.c`): unicast — TK
  станції (key id 0), group — GTK (key id 1); PN і MIC перевіряються в обох
  напрямках, повтори PN і незахищені дані відкидаються. Перевірено на
  EasyBox (OpenWrt 25.12, RT5392L, канал 6) з ноутбуком Intel 7265:
  handshake завершився (`wpa`=1, `eapol_tx`=2, `eapol_rx`=2), станція
  отримала 192.168.4.10/24 через DHCP, ping на 192.168.4.1 — 10/10.
  Те саме перевірено для HT40 (`ht40` і `ht40-`): 135 Мбіт/с, ping 10/10,
  broadcast від станції (QoS Data, No-Ack) приймається без втрат.
- WPA3-Personal (SAE + PMF): beacon/probe/assoc несуть RSN IE з AKM SAE
  (00-0f-ac:8) і MFPC+MFPR; open-автентифікація заборонена. AP приймає
  SAE commit (група 19) і відповідає своїм commit, повторний commit з тими
  самими полями отримує ту саму відповідь; після SAE confirm AP обчислює
  KCK/PMK (SHA-256 KDF), перевіряє confirm і надсилає свій. Після асоціації
  йде 4-way handshake з EAPOL-Key descriptor version 0 (AKM-defined) і MIC
  AES-128-CMAC (16 байт), PTK — з SAE PMK через SHA-256 PRF; message 3
  несе RSN IE, GTK KDE і IGTK KDE (key id 4), дані — CCMP. PMF захищає
  management-кадри лише через IGTK у handshake; окремого BIP немає.
  Перевірено на EasyBox (radio0, канал 36, `rekey 10`) з ноутбуком Intel
  7265 і wpa_supplicant 2.10 (NetworkManager): SAE, 4-way handshake,
  DHCP 192.168.4.10/24, ping на 192.168.4.1 — 10/10, group rekey кожні
  10 с з новим IGTK без розриву з'єднання. Для HT40 на 5 ГГц (канал 36) —
  так само: SAE, DHCP, ping 10/10, `dropped: 0`.
- Груповий rekey (`rekey_sec`, за замовчуванням 3600 с): `inic_ap_tick`
  генерує новий GTK, перемикає key id 1<->2, скидає `gtk_tx_pn` і
  збільшує `gtk_replay` (починається вище за pairwise replay counter, бо
  wpa_supplicant відкидає старіші group-повідомлення). Кожній готовій
  станції йде group message 1 (key_info 0x1382 для WPA2 або 0x1380 для
  WPA3, GTK KDE та IGTK KDE для WPA3 у wrapped Key Data, без RSN IE) з
  повторами через 1 с (до 5 разів); group message 2 (key_info 0x0302 для
  WPA2 або 0x0300 для WPA3, MIC) перевіряється за replay і MIC і знімає
  очікування. У WPA3 rekey також генерує новий IGTK і перемикає його key
  id 4<->5. `rekey` у `inicctl ap-start`. На EasyBox (RT5392L, rekey 10 с) кожні 10 с
  `eapol_tx` і `eapol_rx` зростали на 1, ping 10/10 до і після rekey, з
  power save вимкненим і увімкненим (`dropped`=0). EAPOL-кадри для
  станції в PS теж ставляться в її PS-чергу (з TIM), а не шлються напряму,
  тому rekey працює і з увімкненим power save; на 5 ГГц WPA2 (`ap-start 36
  openmcu5 pass <пароль> radio0 rekey 10`) rekey кожні 10 с давав +1
  `eapol_tx` і +1 `eapol_rx`, ping 10/10 до і після rekey, `dropped`=0.
- Довга стабільність: 6 хв ping кожну секунду на 5 ГГц WPA2 з rekey 10 с —
  360/360 пакетів (0% втрат), `eapol_tx`=`eapol_rx`=45, `dropped`=0.
- ANonce і GTK беруться з пулу ентропії в `struct inic_ap` (SHA-1 від
  лічильників, часу, MAC/SSID, кадрів RX і tick). Це не сертифікований
  CSPRNG, але ключі більше не є детермінованим хешем пароля.

### Обмеження

- WPA2-PSK/CCMP і WPA3-Personal (SAE, група 19 P-256, лише
  hunting-and-pecking, PMF обов'язковий, CCMP). WPA3 H2E/RSNXE, BIP,
  SA Query, WEP, TKIP, WPA, 802.1X/EAP не підтримуються. Для WPA2 PMK
  рахується при `AP_START` (4096 ітерацій PBKDF2). Пул ентропії
  програмний (див. вище), не CSPRNG.
- Швидкості: legacy 802.11b/g/a (unicast OFDM 12 Мбіт/с або CCK 11 Мбіт/с
  для станцій без OFDM, broadcast на найнижчій обов'язковій), а для HT40
  unicast — HT MCS7 (135 Мбіт/с). Немає адаптації швидкості, HT20, VHT,
  A-MPDU/AMSDU і Block ACK.
- Power save: TIM має DTIM period = 1 (кожен beacon — DTIM), до 3 байтів
  bitmap (AID 1..16); черга group-кадрів одна на BSS і не більша за 4 кадри.
- Таймаут неактивності фіксований (300 с); станція зникає ще після
  deauth/disassoc, повторної автентифікації або `AP_STOP`.
- Одна мережа (один BSSID); HT40 вмикається прапорцями `AP_START`.

## Клієнт (STA)

Прошивка містить мінімальний 802.11-клієнт (`firmware/src/sta.c`):
пошук BSS за каналом хоста (probe request і очікування beacon/probe response
з потрібним SSID), Open System authentication, асоціація, дані ToDS/FromDS.
Клієнт працює з відкритою мережею, а якщо в `STA_START` є пароль — з
WPA2-PSK (CCMP, лише unicast/груповий прийом; див. нижче). Шар не
звертається до регістрів напряму; host-тести — `tests/test_sta.c` і
`tests/test_crypto.c`.

| Тип | Значення | Запит | Відповідь |
|-----|----------|-------|-----------|
| `STA_START`  | 22 | `inic_sta_start_req` (44 або 112 байт) | `inic_sta_start_rsp` |
| `STA_STOP`   | 23 | `u32 radio` (порожній = усі) | порожня |
| `STA_STATUS` | 24 | `u32 radio` (порожній = поточний) | `inic_sta_status_hdr` |
| `STA_DATA`   | 25 | `u32 radio` + Ethernet-кадр у повітря | `s32 status` |
| `STA_SCAN`   | 26 | `inic_scan_start_req` (80 байт) | `inic_scan_start_rsp` |
| `STA_SCAN_STOP` | 27 | `u32 radio` | порожня |
| `STA_SCAN_RESULT` | 28 | ні (unsolicited, `seq = 0`) | `u32 radio`, `u32 канал`, 802.11 кадр |
| `STA_SCAN_DONE` | 29 | ні (unsolicited, `seq = 0`) | `u32 radio`, `s32 status` |

```c
struct inic_sta_start_req {     /* всі поля little-endian */
    u32 channel;                /* канал; хост задає його явно */
    u32 ssid_len;               /* 1..32 */
    u8  ssid[32];
    u32 radio;                  /* 0 = radio0, 1 = radio1, 0xffffffff = авто */
    u32 pass_len;               /* 0 = відкрита мережа; 8..63 = pass або 32 = PMK */
    /* pass[64], flags (116-байтна форма): INIC_STA_F_PMK = 1 */
    u8  pass[64];               /* пароль WPA2-PSK; решта байтів нулі */
};
struct inic_sta_start_rsp { s32 status; u32 channel; u8 bssid[8]; };
struct inic_sta_status_hdr {    /* зміщення: 0 running, 4 channel, 8 bssid[8], */
    u32 running, channel;       /* 16 state, 20 rx_mgmt, 24 rx_data, 28 tx_data, */
    u8  bssid[8];               /* 32 dropped, 36 wpa, 40 wpa_state, */
    u32 state, rx_mgmt, rx_data, tx_data, dropped;
    u32 wpa, wpa_state, eapol_tx, eapol_rx;
    u32 last_status, last_reason; /* 52 status асоціації, 56 subtype<<24 | reason */
    u32 dhcp_state;             /* 60 INIC_STA_DHCP_* */
    u8  ip[4], mask[4], gw[4], dns[4]; /* 64, 68, 72, 76 */
    u32 dhcp_tx, dhcp_rx, dhcp_lease; /* 80, 84, 88 (lease у секундах) */
};
```

Стан: `1` scan, `2` auth, `3` assoc, `4` connected, `5` wpa (асоціація є,
іде 4-way handshake). Поля WPA: `wpa` = 1, якщо був пароль; `wpa_state`:
`0` off (відкрита мережа), `1` wait-m1, `2` wait-m3, `3` ready (ключі
встановлені; `state` стає `4`). `last_status` — код відповіді асоціації
(0 = успіх), `last_reason` — останній deauth/disassoc: subtype у бітах
24..31, reason у бітах 0..15. Значення `0xff000000` означає втрату beacon
(таймаут), а не справжній deauth/disassoc. `STA_START` сама викликає вибір каналу.
Після входу в стан `connected` (і готовності WPA) прошивка вмикає
мінімальний DHCP-клієнт: `dhcp_state` `0` off, `1` select (надіслано
DHCPDISCOVER), `2` request (надіслано DHCPREQUEST), `3` bound (оренда
встановлена), `4` renew (почато продовження оренди). Поля `ip/mask/gw/dns`
заповнюються з DHCPOFFER/ACK, `dhcp_tx`/`dhcp_rx` — лічильники кадрів,
`dhcp_lease` — оренда в секундах. Поки оренди немає, DISCOVER/REQUEST
повторюються кожні 3 с. На T1 (половина оренди) клієнт шле DHCPREQUEST
із `ciaddr`, у стані renew повторює його кожні 3 с, а після T2/кінця оренди
знову починає DISCOVER. Для встановленої адреси прошивка відповідає на
ARP-запити та ICMP echo request (echo reply). Коди
`status` для `STA_START`: `-2` неправильний параметр (у т.ч. пароль не
8..63 байт), `-3` канал відхилено радіо, `-4` немає операцій радіо, `-5` у
прошивку ще не завантажено EEPROM (MAC). `STA_DATA`: `-1` клієнт не
з'єднаний (або ще немає ключів), `-2` некоректний кадр, `-4` помилка
передачі.

Радіо вибирається так само, як для AP: `STA_START` — за каналом (1..14 ->
radio1), решта команд — остання запущена STA (або перша запущена, або
radio1). AP і STA на **одному** радіо взаємовиключні: вони ділять кільце RX
і канал, тому `STA_START` зупиняє AP на цьому радіо, а `AP_START` зупиняє
STA. AP на одному радіо і STA на іншому працюють одночасно (самотест:
AP на radio1 ch6, STA на radio0 ch6 до тієї ж мережі).

Кадри `STA_DATA` у напрямку адаптер -> хост приходять без запиту (як
`AP_DATA`, з `u32 radio` + Ethernet-кадр). `STA_DATA` у бік адаптера
приймається лише у стані connected.

```sh
inicctl sta-start 6 open24 radio1                  # відкрита мережа на ch6
inicctl sta-start 6 wpa24 radio1 testpass24        # WPA2-PSK, пароль 8..63 байти
inicctl sta-status radio1                          # стан, BSSID, лічильники
inicctl sta-data radio1 <hex_eth>                  # Ethernet-кадр у повітря
inicctl listen 10                                  # вхідні STA_DATA для хоста
inicctl sta-stop radio1                            # зупинити клієнта
```

### WPA2-PSK (CCMP)

Пароль у `STA_START` (8..63 байти) вмикає WPA2-PSK. Криптографія — софтова,
`firmware/src/crypto.c` (SHA-1, HMAC-SHA1, PBKDF2, PRF, AES-128, RFC 3394
wrap/unwrap, CCMP M=8/L=2). Хід:

1. `STA_START`: PMK = PBKDF2-SHA1(пароль, SSID, 4096, 32). На залізі це
   займає близько 2 с (SHA-1 розгорнуто й зібрано з `-O2`).
2. У probe/assoc запит додається RSN IE: group CCMP, pairwise CCMP, AKM PSK.
3. Після асоціації (`state` = `5`, `wpa_state` = `1`) клієнт приймає
   EAPOL-Key message 1, генерує SNonce, обчислює PTK = PRF-384(KCK, KEK,
   TK), надсилає message 2 з RSN IE і MIC.
4. Message 3: перевірка MIC і ANonce, розшифрування Key Data ключем KEK
   (AES unwrap), витягання GTK із KDE (00-0f-ac:1), надсилання message 4,
   встановлення ключів; `state` стає `4` (connected), `wpa_state` = `3`.
5. Дані: TX — завжди pairwise CCMP (ToDS; для broadcast теж, бо addr1 —
   BSSID), CCMP header + MIC; RX — pairwise для unicast, GTK для кадрів від
   AP із груповою адресою; перевірка PN і MIC. Захищені кадри без ключів і
   незахищені дані після встановлення ключів відкидаються (`dropped`).

Відкрита мережа (без пароля, 44-байтний `STA_START`) працює як раніше.
На залізі перевірено на 2.4 ГГц (RT5392L, канал 6) проти AP ноутбука
(Intel 7265, WPA2-PSK/CCMP): connected, `wpa_state`=3, `eapol_tx`=2,
`eapol_rx`=3, AP підтвердив `EAPOL-4WAY-HS-COMPLETED`; ARP і ICMP в обидва
боки, `dropped`=0. 5 ГГц на залізі ще не перевірено.

Втрата beacon: якщо від BSSID немає beacon довше 2 с (`state` connected
або wpa), STA вважає зв'язок втраченим: переходить у `scan`, скидає ключі/PN,
але **запам'ятовує BSSID** і починає пошук. У стані `scan` STA перебирає
канали: на 2.4 ГГц це 1..13, на 5 ГГц — стандартний список (36..165); на
кожному каналі стоїть 200 мс і шле probe request. Якщо BSSID відомий, STA
приймає лише beacon/probe response від нього (той самий SSID); якщо ні —
будь-який BSS з потрібним SSID. Знайшовши AP на іншому каналі, STA сама
проходить auth, assoc і handshake заново вже на тому каналі. Так само після
deauth/disassoc. Новий `STA_START` скидає збережений BSSID і починає скан з
каналу хоста.

### Обмеження STA

- WPA2-PSK/CCMP для клієнта; WEP, TKIP, WPA3, PMF, 802.1X/EAP і груповий
  rekey підтримується (group message 1/2 → новий GTK, message 2/2). PMK рахується один раз на
  `STA_START`; ключі не перевстановлюються.
- Немає фонового сканування у стані `connected`: перебір каналів іде лише
  в `scan` (старт, втрата beacon, deauth/disassoc). Канал старту задає хост у
  `STA_START`; 5-ГГц список каналів на залізі ще не перевірено.
- Лише legacy-швидкості: management CCK 1 Мбіт/с (2.4 ГГц) або OFDM
  6 Мбіт/с (5 ГГц), дані CCK 11 Мбіт/с (rate 3) або OFDM 12 Мбіт/с
  (rate 6), усе з ACK. Немає HT і power save (клієнт ніколи не ставить
  PM-біт). Вхідні QoS Data кадри приймаються (поле QoS пропускається),
  а передача завжди йде без QoS.
- Повтори: probe/auth/assoc пересилаються кожні 250 мс, поки немає
  відповіді; поки чекаємо message 1, assoc пересилається повторно. Для
  STA прошивка вмикає TSF (infra sync) як джерело часу, бо в режимі
  клієнта він сам не тікає.

## Приклад обміну

```
host -> adapter: HELLO flags=REQ seq=1 len=0
adapter -> host: HELLO flags=RSP seq=1 len=24
host -> adapter: PING flags=REQ seq=2 payload="test"
adapter -> host: PONG flags=RSP seq=2 payload="test"
adapter -> host: LOG  flags=RSP seq=0 payload="inic-open debug firmware started\n"
```

## /dev/inic_dbg

Драйвер `inic_dbg` створює символьний пристрій `/dev/inic_dbg`:

- `write()`: перший байт — тип (`INIC_MSG_HELLO`, `INIC_MSG_PING`), далі
  payload. Драйвер виставляє `INIC_F_REQ` і новий `seq`.
- `read()`: повертає один повний кадр прошивки (заголовок + payload).
- `poll()`: очікує наявність кадру.

Приклад:

```sh
printf '\002ping' > /dev/inic_dbg
cat /dev/inic_dbg
```

## Транспорт на залізі

Прошивка використовує мінімальний polling-драйвер Frame Engine/PDMA RT3883
(`firmware/arch/mips/eth.c`): 32 дескриптори TX/RX, буфери по 2048 байт,
доступ через некешовану область KSEG1 (`0xA0000000 | phys`). Кадри протоколу
передаються в Ethernet-кадрі EtherType `0x88B5`; заголовок `inic_frame_hdr`
іде одразу після 14-байтного Ethernet-заголовка. Щоб кадри з `INIC_MAX_PAYLOAD`
1536 проходили без фрагментації, драйвер `inic_dbg` піднімає MTU інтерфейсу
`wlan` до 1600, а прошивка вмикає jumbo-кадри Frame Engine
(`FE_GDMA1_FWD_CFG`: `JMB_EN` = біт 19, `JMB_LEN` = біти 31:28 = 2, буфери
2048 байт); без цього кадри понад 1514 байт від хоста не приймалися.

Boot ROM спілкується окремим EtherType `0xFFFF` (RACFG). Драйвер `inic_dbg`
скидає iNIC через GPIO, чекає `BOOT_NOTIFY`, заливає Boot ROM-образ
частинами `BOOT_UPLOAD` (до 1024 байт, ACK = той самий `sequence` з ехом
даних) і надсилає `BOOT_STARTUP`.
