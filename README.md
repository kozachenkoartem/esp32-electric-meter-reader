# ESP32-C3 optical electricity meter reader

Автономное ядро ESP-IDF для ESP32-C3 SuperMini и оптического выхода
электросчётчика NEVA 303 1S0, 1600 имп/кВт·ч. Приём импульсов, накопление
энергии и NVS не зависят от доступности Wi-Fi, Mosquitto или Atlas Home.
Сеть передаёт снимки и предоставляет локальную read-only диагностику.

**Статус проверки:** ядро реализовано, но интегрированный аппаратный критерий
точного подсчёта ещё не выполнен. Под сетевой нагрузкой зарегистрированы
пропущенные и лишние импульсы. Результаты прежнего автономного стенда
18 000/18 000 не подтверждают новую интеграцию. См.
[текущий отчёт](docs/reports/autonomous-core-integration.md).

## Подключение

| Соединение | ESP32-C3 |
|---|---|
| LM393 DO, LOW при освещении | GPIO4 |
| LM393 VCC | 3,3 В |
| LM393 GND | GND |
| Временный красный LED, анод через 270 Ом | GPIO5 |
| Катод временного LED | GND |

Фотодиод подключён к LM393 существующим кабелем 60 см. Генератор GPIO5
по умолчанию выключен и разрешается только отдельной TEST-сборкой.

## Подсчёт и точные показания

- GPIO4 захватывает timestamp и уровень обоих фронтов в IRAM ISR и статическую
  DRAM-очередь 512 событий. Сеть, JSON и flash не вызываются из ISR.
- Проверенный `components/pulse_counter/pulse_logic.c` сохраняет фильтр:
  устойчивый LOW 1000 мкс, HIGH 3000 мкс для повторного разрешения,
  минимум 10000 мкс между началами. Длинной блокировки 100 мс нет.
- Задача сначала обрабатывает очередь; при отсутствии событий сверяет уровень
  и подтверждает устойчивость. Несогласование уровня не доказывает прежнюю
  длительность сигнала. Переполнение/ошибка времени сохраняют integrity fault.
- Начальное показание — целое `initial_mwh`, а не округлённое число импульсов.
  При 1600 имп/кВт·ч каждый импульс добавляет ровно 625 мВт·ч. Для другого
  коэффициента сохраняется дробный остаток. Проверяется переполнение uint64.
- Мощность вычисляется по двум принятым импульсам. Отсутствие нового импульса
  делает её устаревшей, а не автоматически равной нулю.

## NVS

Одна версионированная CRC-запись хранит логическую идентичность, installation
epoch, baseline, коэффициент, число импульсов, текущую энергию, остаток и
integrity. Восстановление проверяет согласованность всех величин; импульсы,
полученные во время чтения flash, добавляются как boot-local delta.

Production сохраняет изменившийся снимок раз в **600 с**. RAM обновляется на
каждом импульсе. При внезапном отключении могут потеряться изменения после
последнего подтверждённого сохранения. TEST использует namespace `meter_test`,
production — `meter_prod`. Ошибки чтения/CRC/config и неопределённый commit
не разрешают заменить историю нулём; автоматического `nvs_flash_erase` нет.

Разметка сохраняет NVS `0x9000/0x6000` и PHY `0xf000/0x1000`; factory app
начинается с `0x10000`, размер 2 МиБ. Полное стирание flash удалит историю.

## Локальная конфигурация и сборка

ESP-IDF v5.5.3, ESP32-C3 с flash 4 МиБ. Создайте приватный
`config/local.defaults` по `config/local.defaults.example`, ограничьте доступ
к файлу и замените placeholders локальными значениями. Этот файл, итоговый
sdkconfig и build содержат секреты и не добавляются в Git.

Укажите фактическое начальное показание в мВт·ч, например 123,456 кВт·ч →
`123456000`. Пустой baseline не является нулём: абсолютные показания останутся
неподтверждёнными. Существующая NVS должна совпадать с commissioning metadata.
Брокер должен иметь доступный с ESP LAN-адрес, а не loopback Atlas.

```sh
. /path/to/esp-idf/export.sh
idf.py -B build-production -D SDKCONFIG=sdkconfig.production.local \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;config/local.defaults' build
python tools/flash_build.py build-production
```

Для отдельного стенда создайте приватный `config/test.local.defaults` с TEST
учётной записью MQTT и тестовым baseline; рабочие показания туда не переносите.

```sh
idf.py -B build-bench -D SDKCONFIG=sdkconfig.bench.local \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;config/test.local.defaults;config/bench.defaults' build
python tools/flash_build.py build-bench
```

`SDKCONFIG_DEFAULTS` задаёт начальные значения новой конфигурации. Существующий
sdkconfig имеет приоритет: при изменении режима используйте отдельную пару
sdkconfig/build и проверьте `METER_TEST_MODE` перед прошивкой.

## MQTT и read-only web

Существующий Mosquitto, MQTT 3.1.1, QoS 1, отдельная учётная запись и ACL.
Production prefix `atlas/meter/<device_id>`, TEST
`atlas/test/meter/<device_id>`:

| Суффикс | Retained | Обычный интервал |
|---|---|---|
| `state` | да | 60 с и reconnect |
| `power` | нет | 10 с и reconnect |
| `availability` | да | online/LWT |

uint64 передаются десятичными строками. Epoch, boot, connection и sequence
разделяют установки, перезапуски и повторную доставку. PUBACK означает приём
брокером, но не подтверждает сохранение Atlas. Очереди и ожидание ACK ограничены;
история offline не накапливается в MQTT outbox. SNTP необязателен; допустим
явно заданный локальный сервер. При отсутствии UTC сохраняется receipt time Atlas.

`GET /` — встроенная адаптивная страница без CDN; `GET /api/v1/status` —
диагностика приёмника, показаний, NVS, Wi-Fi, MQTT, heap и TEST-стенда.
Пароли не возвращаются. HTTP предназначен для доверенной локальной сети.
Полный wire contract описан в Atlas Home `docs/mqtt-contract.md`.

## Проверки

```sh
python3 tools/run_host_tests.py --output-dir /tmp/meter-host-tests
python3 tools/check_iram.py build-bench/esp32-electric-meter-reader.elf --bench
```

Host runner запускает C-тесты с ASan/UBSan и Python-анализатор прежних UART
прогонов. Он проверяет фильтр, exact math, NVS fault injection, production
cadence, завершение stress-режима и события сетевого старта. Он не заменяет
испытание реального IRQ/радио/flash. IRAM checker проверяет выбранные символы;
транзитивные вызовы и данные дополнительно требуют проверки ELF/disassembly.

GitHub Actions (`.github/workflows/unit-tests.yml`) запускает этот host runner
на Ubuntu 24.04 / Python 3.12 при push, pull request и ручном запуске.
Ошибки ASan/UBSan завершают job с ошибкой. ESP-IDF, плата и credentials для
этих тестов не нужны; сборка firmware, IRAM checker и физические испытания
в этот workflow не входят.

Текущий GPTimer-стенд запускает 12 серий: 20 / 18,4 / 10 / 1 Гц ×
10 / 15 / 20 мс, по 1000 импульсов, около 61 минуты. GPIO5 управляется
cache-safe таймером; приёмник не использует эталон генератора для подсчёта.
Matched/missing/extra сопоставляются один к одному в окне 0–15 мс.
Результаты доступны через TEST-only `GET /api/v1/bench/results`; raw trace,
если включён, — `GET /api/v1/bench/edges`.

Дополнительно `config/stress.defaults` ускоряет NVS/MQTT первые 600 с,
затем возвращает штатные интервалы. `config/diagnostic.defaults` задаёт
короткие серии и trace. Для каждого прогона необходимы отсутствие missing,
extra, queue/timestamp/integrity faults и измеренные периоды/ширины в пределах
100 мкс от номинала, включая реальные NVS erases и восстановление связи.
Старые `analyze_capture.py` и `--until-matrix-done` относятся к UART-формату
прежней 18-серийной матрицы, а не к новому `BENCH`/JSON.

Не открывайте serial monitor посреди аппаратного прогона: USB control lines
могут перезапустить плату. Нулевые queue overflows не исключают аналоговых
помех и слияния быстрых фронтов до входа ISR. Для независимой физической
проверки формы DO необходим осциллограф/логический анализатор.

Прежние данные и рекомендации по LM393:
[диагностический отчёт](docs/reports/lm393-stage3.md).
