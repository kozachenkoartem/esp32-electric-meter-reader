# ESP32-C3 optical electricity meter reader

Firmware for an ESP32-C3 SuperMini that will become an autonomous optical
reader for the LED pulses of a three-phase NEVA 303 1S0 electricity meter
(1600 imp/kWh). The final device will send readings to Atlas Home.

## Current bench-test stage

At this stage, the firmware only generates test light pulses. GPIO5 is a
digital output and emits one active-HIGH pulse per second:

- HIGH: 333 ms
- LOW: 667 ms
- period: 1000 ms

GPIO5 is set to LOW during startup before the FreeRTOS pulse-generator task
is created. The USB/UART console logs firmware startup and the count of
generated pulses.

This generator is temporary. GPIO4 will later receive meter pulses from an
LM393 photodiode module. Pulse reception, energy accounting, Wi-Fi, Atlas
Home integration, OTA, the web interface, PWM, and variable pulse rates are
intentionally not implemented yet.

## Test LED wiring

Connect the LED anode to GPIO5 through a 270 Ohm resistor. Connect the LED
cathode to GND.

The test LED and resistor are used only on the bench and will be removed
after testing.

## Build and flash

With ESP-IDF v5.5.3 installed:

```sh
. /path/to/esp-idf/export.sh
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

Replace `/dev/ttyUSB0` with the serial port assigned to the ESP32-C3.
