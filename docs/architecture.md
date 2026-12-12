<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Architecture

How the driver is put together, and how it finds faults and gets back
to measuring by itself. It cites the SHT4x datasheet by section or
table, so the facts can be checked; it does not copy from it.

## Layers

The sensor code is portable C99. Only a thin outer layer knows about
QNX, so the rest runs on the build machine against a simulated sensor.

![The layers of rht-sht4x. Programs open and read /dev/rht0. The resource
manager answers them from the record ring, which the sensor thread fills. The
sensor thread works with a state machine that recovers from faults, and reaches
the sensor through Sensirion's driver, which is unchanged. The QNX platform
layer reaches the SHT40 through messages to i2c-bcm2711. In tests, a simulated
sensor takes its place.](architecture.svg)

| Layer | File | What is in it |
|---|---|---|
| Resource manager | `src/rht_resmgr.c` | descriptors, blocked readers, notify, `devctl()` and the commands to the sensor thread |
| Process | `src/rht_main.c` | options, attach, privilege drop, threads and signals |
| | `src/rht_opts.c` | option checks |
| Record ring | `src/rht_ring.c` | the records, with one position per reader |
| Sensor thread | `src/rht_chip.c` | what the thread does with each event |
| | `src/rht_core.c` | bring-up, measurement, and the heater pulse and its guard |
| | `src/rht_units.c` | sensor ticks to milli-degrees and milli-percent |
| State machine | `src/rht_state.c` | decisions only, no I/O |
| Sensirion's driver | `sensirion/` | unchanged |
| | `src/rht_hal.c` | Sensirion's I2C functions on the bus operations |
| QNX platform layer | `src/rht_qnx.c` | `/dev/i2c1`, timers, the channel and events |
| Simulated sensor | `src/rht_simdev.c`, `sim/` | used by the tests and by `-b sim` |

Only `rht_main.c`, `rht_resmgr.c`, `rht_qnx.c` and the tools include
QNX headers. The other files build with any C99 compiler, and the host
tests run them.

## Threads

| Thread | What it does |
|---|---|
| sensor thread (`rht-chip`) | the only thread that talks to the sensor. It waits for one event at a time: a measurement period, the tick every second, the simulated sensor's clock, a client's command, or the stop. |
| resource manager (the main thread) | answers `open()`, `read()`, `select()` and `devctl()`, wakes blocked readers when records come, and passes `SET_CONFIG` and `HEATER` to the sensor thread |
| signal thread (`rht-signal`) | turns SIGTERM, SIGINT and SIGHUP into the stop event |

After every event the sensor thread publishes the state, the counters
and the configuration under the ring's lock, so `DCMD_RHT_GET_STATS`,
`GET_INFO` and `GET_CONFIG` answer from a consistent copy without
waiting for the sensor.

At start-up the main thread opens the I2C bus and attaches the path, and
then gives up the privileges that took, before it starts the sensor
thread. With a security policy in force it gives them up by changing
type with `secpol_transition_type()`, and otherwise by dropping from root
to the user given with `-U`. The bus is opened first, so that the second
type needs no abilities for it.

## States and recovery

The driver finds the faults below by itself and gets back to measuring
without help. `src/rht_state.c` makes the decisions: given the state
and an event, it returns the next state and what to do. It does no
I/O. `src/rht_chip.c` carries that out on the sensor thread with the
core's sequences, keeps the counters and writes the log lines. Both
are portable, so the host tests run them against the simulated sensor.

| State | What the driver does | Leaves it when |
|---|---|---|
| `INIT` | not measuring: before the first bring-up, and after a stop | the bring-up works: `RUN`. The sensor does not answer: `RECOVERY`; `/dev/rht0` stays, and readers wait. A bad option stops the driver before this |
| `RUN` | measures on each period | 3 failed measurements in a row: `RECOVERY` |
| `RECOVERY` | the bring-up again on every tick | it works: `RUN` |

The bring-up is a soft reset, which stops anything the sensor was
still doing (SHT4x datasheet, section 4.8), then the serial number,
then the first measurement. The first record after a bring-up from
`RECOVERY` carries `RHT_REC_RESTART` when the sensor had already run
before the outage. When `RECOVERY` came straight from `INIT` (no
answer at start-up), the first record is simply the first one.

| Fault | How the driver sees it | What it does |
|---|---|---|
| A command not acknowledged | the write fails | counts `i2c_errors`; no record this period; 3 failed measurements in a row: `RECOVERY` |
| No answer after a measurement | the read is not acknowledged: the sensor is still busy or gone (section 4.1) | counts `i2c_errors` and a failed measurement; the next period measures again |
| No answer yet after a heater pulse | the read is not acknowledged | reads again, up to 3 times 5 ms apart, because a pulse may run longer than Sensirion's driver waits (Table 9); counts `read_retries` |
| Bad CRC (section 4.4) | Sensirion's driver reports it | counts `crc_errors` and measures again at once, because an answer can be read only once; a second bad CRC fails the measurement. A heater pulse is not run again, as that would heat again |
| Sensor gone: unplugged, the wrong address | every transfer fails | `RECOVERY`, one log line; the tries on each tick are not logged and count their failed transfers in `i2c_errors` |
| Sensor busy for longer than it should be | commands and reads are not acknowledged | the same as a sensor that is gone. The next bring-up sends a soft reset, which stops a running command (section 4.8). Whether a busy sensor acknowledges it is not known; if it does not, the driver tries again on every tick |
| Another sensor plugged in | the serial number read at a bring-up differs | counts `sensor_changes`, logs both serial numbers, `RHT_REC_RESTART`, and `DCMD_RHT_GET_INFO` shows the new serial |
| The sensor lost power and came back (brown-out) | nothing, if it answers at the next measurement | nothing needed: the sensor keeps no settings |
| Slow reader | it falls more than the ring behind | it moves on to the oldest record kept, flagged `RHT_REC_LOST` for that reader only |
| The driver stops (SIGTERM, SIGINT, SIGHUP) | the stop event | a heater pulse that runs is finished first and its client gets the record; blocked readers get `ENODEV`, `select()` waiters are woken, `/dev/rht0` goes |
| The driver is killed or crashes | the process ends | `/dev/rht0` goes and blocked readers get `ESRCH`; `plms` can start the driver again, and clients open the path again |

Some details:

- A heater pulse that reached the sensor counts for the state machine
  like a measurement, good or failed. A pulse the guard refuses counts
  for nothing.
- A heater pulse is refused with `EAGAIN` outside `RUN`.
- Periods that fall due while a heater pulse runs are skipped and
  counted in `skipped`, not measured late. Each period event carries
  the time its period fell due, and the number of periods it stands
  for when the timer counted some as overruns, so the sensor thread
  decides by those times, not by when it handles the event.
- `SET_CONFIG` with a new period starts the new period timer before
  anything else changes. If the timer cannot be started, the command
  fails and the period and precision stay as they were.
- The serial number is read only at a bring-up. A sensor swapped
  without three measurements failing in between is not noticed until
  the next bring-up.
- A driver started again while the sensor is still in a heater pulse,
  for example after a crash, sends the soft reset while the sensor is
  busy. If the sensor takes it, the pulse stops and the driver runs at
  once. If it refuses it, the bring-up fails, and the try on the next
  tick after the pulse works. The host tests run both.
- Log lines name the change and the reason, for example
  `RECOVERY: 3 measurements in a row failed at 0x44 on /dev/i2c1: Input/output error at the write (I2C status 0x10)`.
  Changes of state, bus errors and bad CRCs are each limited to five
  lines a second, so one kind cannot flood the log or hide another.
- The driver never sends the I2C general call reset: it would reset
  every chip on the bus that listens to it (section 4.8). The soft
  reset is addressed to the sensor alone.

## Tests

`make check` builds the host tests and runs them; see
[testing.md](testing.md). The state machine tests take every state
with every event. The recovery tests run `src/rht_chip.c` with the
core on the simulated sensor and inject its faults: commands not
acknowledged, an unplugged sensor, bad CRCs, a power loss, a swapped
sensor, a sensor that stays busy (also in the middle of a
measurement), the wrong address, and a restart during a heater pulse.
After each, the state, the log lines, the counters and the record
flags must say what happened, and the simulated sensor must have seen
no command the driver could have avoided.
