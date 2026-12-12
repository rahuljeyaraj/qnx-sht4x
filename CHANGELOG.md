<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.1.0] - 2026-12-12

The first release.

### Added

- `rht-sht4x`, a resource manager for one Sensirion SHT4x on I2C. It
  attaches `/dev/rht0` as root and then runs as the user given with
  `-U`. It measures on a timer, once a second at high precision by
  default, from every 100 ms to once an hour, at high, medium or low
  precision.
- Records of 32 bytes with the temperature in milli-degrees Celsius,
  the relative humidity in milli-percent (not clamped, flagged when
  outside 0 to 100 %), the sensor's own output words, a sequence number,
  flags and the `CLOCK_MONOTONIC` time of the measurement.
- Blocking and non-blocking `read()`, `select()`, `poll()` and
  `ionotify()`, and several readers at once, each with its own position:
  a slow reader loses only its own records, flagged `RHT_REC_LOST`.
- `devctl()` commands in `include/rht.h`: driver info with the sensor's
  serial number, get and set the period and precision, counters, skip
  to the newest record, and a heater pulse of 20, 110 or 200 mW for
  100 or 1000 ms. A guard refuses a pulse that would heat more than
  10 % of the time, or one while the sensor reads above 65 °C. Records
  are flagged `RHT_REC_HEATED` for 10 s after a 100 ms pulse and 30 s
  after a 1000 ms pulse, while the sensor still reads off.
- Recovery without help: when the sensor stops answering, the driver
  goes to `RECOVERY`, brings it up again on every tick, flags the first
  record afterwards `RHT_REC_RESTART` and notices a swapped sensor by
  its serial number. Bus errors, bad checksums and periods skipped
  during a heater pulse are counted; each change of state is logged
  once, and failure log lines are limited per kind.
- `-b sim`: the driver runs on a simulated SHT4x, with a script and a
  control file for air changes and faults, for trying applications and
  the driver without the sensor.
- `rht-cat`, a client that prints records and runs the `devctl()`
  commands, and `rht-check`, a tool that checks the I2C bus and the
  sensor through the driver's own code.
- `config/plms.conf.example` for running the driver under `plms`, and
  `config/sim.script.example` for the simulated sensor.
- Sensirion's SHT4x driver (`embedded-i2c-sht4x` 1.1.0, BSD-3-Clause),
  unchanged, in `sensirion/`.
- Host tests of the sensor code against the simulated SHT4x
  (`make check`), and documents on building, wiring, usage, the
  architecture and testing in `docs/`.
- Wiring for Adafruit's SHT40 board (4885), the board the driver was
  tested on, and the checks run on the real sensor.
- Running with a QNX security policy. The driver attaches its path with
  `secpol_resmgr_attach()`, so a `mount_point` rule can set the owner,
  the permissions and an access control list of `/dev/rht0`. After
  start-up it changes type with `secpol_transition_type()`, so it can be
  started with its type as an ordinary user and never run as root.
  Without a policy nothing changes.
- `config/secpol.txt.example`, the rules for the driver in a QNX security
  policy, with a comment for each right.

[unreleased]: https://github.com/rahuljeyaraj/qnx-sht4x/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/rahuljeyaraj/qnx-sht4x/releases/tag/v0.1.0
