# Optical Pulse Reception Design

## Intent

This bench-test firmware must verify that the ESP32-C3 can reliably receive
the active-LOW pulse produced by the LM393 photodiode module on GPIO4 while
it emits its own optical stimulus through the temporary LED on GPIO5. The
test must make missed, duplicate, and queue-lost events diagnosable before
the project moves on to electricity-meter accounting.

## Goals

- Configure GPIO4 as a falling-edge input for the LM393 DO output.
- Keep the ISR short: timestamp the edge and enqueue an event without
  logging or blocking.
- Reject edges within a configurable 10 ms debounce interval in a receiver
  task, rather than in the ISR.
- Retain GPIO5 generation with a 50 ms HIGH phase and a 1000 ms period as
  the default profile.
- Exercise the optical path with fixed, named profiles that retain the 50 ms
  HIGH phase and vary only the period: 1000 ms, 500 ms, then 200 ms, with 60
  pulses in each profile before cycling.
- Maintain 64-bit generated, received, rejected, and ISR-queue-overflow
  counters, along with timing diagnostics.
- Print a coherent 10-second statistics snapshot and a final result when a
  finite run stops.
- Allow a long test without reset. A named pulse-limit constant of zero means
  continuous cycling; a nonzero limit stops generation, waits one maximum
  profile period, and prints final diagnostics.
- Unit-test the pure time-filter logic on the host.

## Non-goals

- GPIO4 meter accounting, kWh conversion, persistence, Wi-Fi, network
  protocols, OTA, a web UI, or external runtime controls.
- Treating a momentary difference between generated and received totals as a
  failure while light is still in flight through the optical path.

## Architecture

`app_main` configures GPIO5 as an output forced LOW and GPIO4 as a floating
digital input with a falling-edge interrupt. It creates a FreeRTOS queue of
timestamped GPIO4 edges, starts a generator task, a receiver task, and a
statistics task, then registers the GPIO ISR.

The ISR reads the ESP-IDF monotonic microsecond clock with
`esp_timer_get_time()` and sends a compact event to the queue using
`xQueueSendFromISR()`. A full queue increments a separately reported
diagnostic counter. The receiver owns debounce state: it accepts an event
only when it is at least `kMinimumEdgeIntervalUs` after the previous
accepted event, records the interval, and updates shared statistics under a
FreeRTOS-compatible critical section. This keeps filtering and logging out
of the ISR without losing its original timing.

The generator uses `vTaskDelay()` only. It emits named profiles with 50 ms
HIGH time and 1000 ms, 500 ms, and 200 ms periods; each profile runs for 60
pulses before the next one. The 1000 ms profile is first. The GPIO5 rising
edge starts LED illumination, so its monotonic timestamp is recorded in a
bounded, protected ring. A received active-LOW GPIO4 falling edge strictly
matches the oldest pending generated timestamp when the delay is in the
0-150 ms window. Older pending generated timestamps are marked unmatched;
an accepted edge without a pending match is separately reported as an
unmatched receive. This is a diagnostic correlation, not a substitute for
the raw counters: false edges can make a simple difference ambiguous.

For a finite run, the global pulse limit applies across profiles. After its
last LOW phase, the generator remains stopped for one 1000 ms drain period.
The final summary reports PASS only when generated and received totals match,
the ISR queue-overflow and unmatched-edge counts are zero, and the drain has
completed. Rejected edges are reported as comparator-noise diagnostics; they
do not by themselves make the run fail because they never entered the
accepted total.

The last requested 333/667 ms working-tree adjustment is superseded by this
stage's explicit 50/950 ms generator requirement.

## Data and Concurrency

- The ISR sends `int64_t` timestamps through a queue with fixed capacity.
- The generator and receiver update shared 64-bit counters only while holding
  one `portMUX_TYPE` lock; the statistics task copies the entire snapshot
  under that same lock and logs after releasing it.
- Queue overflow, rejected debounce edges, accepted input edges, generated
  pulses, unmatched accepted edges, and last interval/delay are distinct
  fields.
- API failures from GPIO setup, ISR-service installation, queue allocation,
  and task creation are fatal via `ESP_ERROR_CHECK` or explicit checks.

## Verification

- A host test executable exercises the pure acceptance predicate at the
  exact 10 ms boundary, below it, on the first event, and with large
  timestamps.
- `idf.py build` compiles the ESP32-C3 target.
- The connected board is flashed through its uniquely identified
  `/dev/ttyACM0` port.
- Serial output is observed across profile changes. A finite pulse limit is
  used for a final drain and comparison; continuous mode is available for a
  prolonged observation.

## Open Choices Settled By This Design

- No additional physical control is needed to stop a finite test; the named
  compile-time limit controls it.
- GPIO4 uses no internal pull resistor because the LM393 supplies a defined
  push-pull digital DO level at 3.3 V.
- The initial debounce threshold is 10 ms, deliberately far below the 200 ms
  shortest planned period while suppressing comparator chatter.
