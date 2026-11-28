# ESP32-C3 optical electricity meter reader

ESP-IDF bench firmware for ESP32-C3 SuperMini. The final device is intended
to read LED pulses from a three-phase NEVA 303 1S0 meter (1600 imp/kWh) and
send readings to Atlas Home. The current firmware tests only the optical
path; there is no networking, persistence, energy conversion, OTA, or web UI.

## Wiring

| Connection | ESP32-C3 |
|---|---|
| Temporary red LED anode via **270 Ohm** resistor | GPIO5 |
| Temporary LED cathode | GND |
| LM393 DO (LOW when illuminated) | GPIO4 |
| LM393 VCC | 3.3 V |
| LM393 GND | GND |

The photodiode connects to the LM393 module through the existing 60 cm cable.
GPIO5 starts LOW and stays LOW after the test matrix. The test LED is temporary.

## Receiver

GPIO4 uses interrupts on both edges. The ISR only samples the monotonic
microsecond timestamp and pin level, queues the event, and records queue
overflow. It does not log. An interrupt is **not** counted as a pulse by itself.

The receiver task runs an independent state machine:

1. Wait for stable HIGH before arming.
2. After FALLING, require LOW for **1000 us** before accepting one pulse.
3. Ignore further LOW samples until HIGH has remained stable for **3000 us**.
4. Require at least **10000 us** between accepted pulse starts.

Repeated samples of the same level do not restart the stability timer. Short
HIGH excursions do not rearm the receiver. The filter has no dependency on
GPIO5 timing or the selected frequency. There is no 100 ms lockout.

`idf.py menuconfig` → **Optical bench test** configures LOW/HIGH stability,
the minimum start interval, the pulse count, and detailed diagnostics.
The FreeRTOS tick rate is 1000 Hz for idle qualification; edge timestamps
come from `esp_timer_get_time()`, not the tick counter.

## Generator and verification

On boot the generator runs all combinations of **20, 18.4, 15, 10, 5, 1 Hz**
and **10, 15, 20 ms** light duration, highest frequency first. Each combination
defaults to **1000 pulses**. The full matrix takes about **74 minutes** plus
dark intervals and output. The generator then stops; it does not restart the
device or loop the matrix.

A one-shot `esp_timer` wakes a FreeRTOS task at absolute microsecond
deadlines. Rational periods (e.g. 1,000,000 / 18.4 us) are accumulated without
rounding to integer milliseconds or allowing tick-delay drift. Actual period
and HIGH-duration minima/maxima are recorded. A late start that would leave
less than 5 ms LOW aborts that series and invalidates it.
The host analyzer additionally requires **all measured period and width
extrema within 100 us of nominal**. A firmware `PASS` alone is preliminary;
the complete matrix must also pass this independent timing validation.

Every series has a 2-second dark check and a 100 ms post-generation drain.
Accepted timestamps are matched one-to-one to actual GPIO5 start timestamps
within a **0–15 ms** optical-delay window. `missing` and `extra` are reported
separately. Matching count totals alone is insufficient. Matching cannot
distinguish a false pulse that replaces a missing real pulse within the same
15 ms window; an oscilloscope/logic analyser is needed for stronger physical
proof.

64-bit statistics are protected with one critical-section lock; UART output
runs outside it. Queue/storage overflow, invalid timestamp order, counter
saturation, and generator deadline errors invalidate a test. The console
prints progress every 10 seconds and `RESULT`/`TIMING`/histograms after each
series. Raw and LOW-sample inter-event histograms use bins [0,1), [1,5),
[5,10), [10,20), [20,30), [30,50), [50,infinity) ms. These include normal
transitions as well as chatter; consecutive-flash samples disambiguate them.

With detailed diagnostics enabled, up to 512 events covering the first five
successive flashes are retained and printed **after** generation stops.
The CSV records timestamp, sampled level, interval, flash offset, previous
level duration, and whether that LOW start was accepted after qualification.
RISING events are rearm events, not accepted starts. A repeat of the same
sampled level is explicitly identified: pin sampling cannot reconstruct
transitions shorter than ISR latency, and interrupts may coalesce.

## Build, flash, capture, tests

ESP-IDF v5.5.3:

```sh
. /path/to/esp-idf/export.sh
idf.py build
idf.py -p /dev/ttyACM0 flash
python tools/capture_serial.py --seconds 4700 --until-matrix-done --output /tmp/matrix.log
python tools/analyze_capture.py /tmp/matrix.log --output /tmp/matrix-report
```

The capture keeps one serial connection open for the full experiment. Port
opening/closing may reset the USB-connected board depending on driver/control
line behaviour; avoid repeatedly opening a monitor during a run.

Host-only verification:

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -I main \
  tests/pulse_logic_test.c main/pulse_logic.c -o /tmp/pulse_logic_test
/tmp/pulse_logic_test
python3 -m unittest discover -s tests -p 'test_*.py' -v
```

The C tests exercise chatter, short LOW, false HIGH rearming, duplicate
samples, sustained LOW, 64-bit timestamps, invalid time/configuration, and
1000 pulses at each frequency/duration combination. Python tests verify
capture parsing and rejection of incomplete or misleading equal-total runs.

## Results and hardware limitations

See [the diagnostic report](docs/reports/lm393-stage3.md) for measured results,
the test matrix, and saved consecutive-flash samples. Results apply to this
specific LED/photodiode alignment, threshold, cable, supply and ambient light.
Final electricity-meter testing remains a separate stage.

If the input chatters or loses pulses, first adjust the LM393 threshold in
small increments while observing both dark and illuminated states. Keep the
3.3 V wiring unchanged and use an insulated screwdriver, avoiding adjacent
contacts. Find a setting with idle HIGH and illuminated LOW with margin on
both sides. The indicator alone does not prove a clean digital waveform.

If no robust threshold exists, inspect VCC decoupling, route/twist the
photodiode cable away from switching wires, and inspect the module schematic
for comparator hysteresis. Positive feedback or an RC input filter may be
needed, but resistor/capacitor values must be selected from the actual circuit
and oscilloscope measurements so that 10 ms flashes and 50 ms periods survive.
Do not add a long software lockout to conceal an analogue problem.
