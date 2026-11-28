# Optical Pulse Reception Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Verify the LM393 optical signal on GPIO4 against generated GPIO5 test flashes without missing or accepting extra pulses.

**Architecture:** GPIO4's falling-edge ISR timestamps and enqueues events; a receiver task applies the 10 ms filter and updates protected 64-bit statistics. A separate generator task cycles named 50 ms-HIGH timing profiles, while a statistics task snapshots and prints coherent diagnostics every 10 seconds.

**Tech Stack:** ESP-IDF v5.5.3, FreeRTOS queues/tasks/critical sections, ESP GPIO driver, `esp_timer_get_time`, C host unit tests.

**Spec:** `docs/superpowers/specs/2026-11-28-optical-pulse-reception-design.md`

## Global Constraints

- GPIO4 receives LM393 DO as active LOW and uses a falling-edge interrupt.
- GPIO5 must use a 50 ms HIGH phase; its default profile period is 1000 ms.
- The initial minimum accepted GPIO4-edge interval is exactly 10 ms.
- Every reported generated, received, rejected, and queue-overflow count is `uint64_t`.
- ISR code may timestamp, enqueue, update overflow diagnostics, and yield only; it must not log or block.
- No Wi-Fi, network protocol, persistence, power accounting, OTA, web UI, or meter integration.
- Existing uncommitted 333/667 ms GPIO5 change is superseded by this stage's 50/950 ms requirement.

## Review Focus

- Queue-full ISR events must increase diagnostics rather than silently vanish; hardware test observes zero overflow.
- An edge exactly 10 ms after the accepted event must pass; an edge below it must be rejected; host tests own this.
- A false edge must not consume a generated timestamp outside the 0-150 ms correlation window; receiver-task tests own this via pure matching helper.
- 64-bit snapshots must not tear while generator and receiver update data; statistics uses the shared critical section.
- Stopping after a finite global limit must preserve the final 1000 ms drain before declaring a result; hardware run owns this check.

---

### Task 1: Testable Timing Logic

**Files:**
- Create: `main/pulse_logic.h`
- Create: `main/pulse_logic.c`
- Create: `tests/pulse_logic_test.c`

**Interfaces:**
- Produces: `bool pulse_logic_accept_edge(int64_t timestamp_us, int64_t *last_accepted_us, int64_t minimum_interval_us)`.
- Produces: `bool pulse_logic_match_generated(int64_t received_us, int64_t generated_us, int64_t maximum_delay_us, int64_t *delay_us)`.

- [ ] **Step 1: Write failing host tests**

```c
assert(pulse_logic_accept_edge(10000, &last, 10000));
assert(!pulse_logic_accept_edge(19999, &last, 10000));
assert(pulse_logic_accept_edge(20000, &last, 10000));
assert(pulse_logic_match_generated(150000, 0, 150000, &delay));
assert(!pulse_logic_match_generated(150001, 0, 150000, &delay));
```

- [ ] **Step 2: Run the host test and verify it fails**

Run: `cc -std=c11 -Wall -Wextra -Werror -I main tests/pulse_logic_test.c main/pulse_logic.c -o /tmp/pulse_logic_test && /tmp/pulse_logic_test`

Expected: compilation failure because `pulse_logic.c` and its functions do not exist.

- [ ] **Step 3: Implement the pure timing predicates**

Use signed 64-bit microsecond timestamps. The first edge is accepted; an interval equal to the threshold is accepted. A match requires a nonnegative delay no larger than 150 ms.

- [ ] **Step 4: Run host timing tests**

Run: `cc -std=c11 -Wall -Wextra -Werror -I main tests/pulse_logic_test.c main/pulse_logic.c -o /tmp/pulse_logic_test && /tmp/pulse_logic_test`

Expected: exit 0.

### Task 2: GPIO4 Receiver and Optical Test Runtime

**Files:**
- Modify: `main/CMakeLists.txt`
- Modify: `main/main.c`
- Modify: `README.md`

**Interfaces:**
- Consumes: `pulse_logic_accept_edge` and `pulse_logic_match_generated` from Task 1.
- Produces: bootable ESP32-C3 optical-test firmware with GPIO4 statistics.

- [ ] **Step 1: Configure runtime constants and shared state**

Define named constants for GPIO4, queue capacity, 10 ms debounce, 150 ms correlation window, 10-second statistics interval, finite global pulse limit, and all three generator profiles (50 ms HIGH with 1000/500/200 ms periods, 60 pulses each). Use one `portMUX_TYPE` to protect the complete statistics snapshot and pending generated-timestamp ring.

- [ ] **Step 2: Implement the minimal GPIO ISR pipeline**

Configure GPIO4 as input without internal pulls and falling-edge interrupt. Create the queue before adding an `IRAM_ATTR` handler. The handler timestamps with `esp_timer_get_time()`, calls `xQueueSendFromISR`, increments queue-overflow diagnostics on failure, and uses the task-woken flag for its yield.

- [ ] **Step 3: Implement receiver and generator tasks**

The receiver task filters queue timestamps, records 64-bit accepted/rejected counts and last interval, and FIFO-correlates accepted edges to pending GPIO5 HIGH timestamps. The generator starts GPIO5 LOW, records each HIGH timestamp, delays for the active phase and profile remainder with `vTaskDelay`, increments its 64-bit count after each pulse, cycles profiles, and stops after a nonzero global limit.

- [ ] **Step 4: Implement statistics and final drain**

The statistics task copies one lock-protected snapshot and logs the requested five fields every 10 seconds, plus queue-overflow, unmatched, profile, and optical-delay diagnostics. For finite runs, wait one 1000 ms drain period, expire unmatched generated timestamps, and print a final pass/fail summary according to the design.

- [ ] **Step 5: Update CMake and README**

Compile `pulse_logic.c` into `main`; document GPIO5 LED wiring, GPIO4 LM393 DO wiring, active-low falling-edge behavior, profiles, 10 ms filter, finite-run limit, and the interpretation of temporary count differences.

- [ ] **Step 6: Build the ESP-IDF project**

Run: `. /mnt/big/home/akozachenko/esp/esp-idf-v5.5.3/export.sh && idf.py build`

Expected: ESP32-C3 image builds successfully.

### Task 3: Hardware Experiment, Review, and Commit

**Files:**
- Verify: `build/`
- Verify: all changed source, tests, and README files.

**Interfaces:**
- Consumes: completed firmware and host tests from Tasks 1-2.
- Produces: flashed board evidence and committed implementation.

- [ ] **Step 1: Run the host timing tests**

Run: `cc -std=c11 -Wall -Wextra -Werror -I main tests/pulse_logic_test.c main/pulse_logic.c -o /tmp/pulse_logic_test && /tmp/pulse_logic_test`

Expected: exit 0.

- [ ] **Step 2: Flash the uniquely identified board**

Run: `. /mnt/big/home/akozachenko/esp/esp-idf-v5.5.3/export.sh && idf.py -p /dev/ttyACM0 flash`

Expected: `Hash of data verified` and `Done`.

- [ ] **Step 3: Observe serial statistics through a complete profile cycle**

Run a bounded serial monitor session long enough to capture the 1000 ms, 500 ms, and 200 ms profiles and at least one 10-second snapshot. Confirm accepted GPIO4 events follow generated GPIO5 pulses and report any mismatch, rejected event, unmatched event, or queue overflow rather than hiding it.

- [ ] **Step 4: Inspect and review the completed diff**

Run `git diff --check`, inspect the staged diff, and request an independent code review. Address Critical and Important findings before commit; record any deferred Minor findings.

- [ ] **Step 5: Commit the finished stage**

Run: `git commit -m "feat: verify optical pulse reception"`

Expected: commit includes source, tests, documentation, and the approved design/plan.
