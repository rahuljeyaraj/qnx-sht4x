<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- `rht-sht4x`, a resource manager that measures with the SHT4x on a
  timer and serves the records at `/dev/rht0`: blocking and
  non-blocking reads, several clients each with its own position,
  `select()` and `poll()`, and `devctl()` commands for its info,
  configuration and counters and for a guarded heater pulse. Records
  are flagged `RHT_REC_HEATED` for 10 s after a 100 ms pulse and 30 s
  after a 1000 ms pulse, while the sensor still reads off.
- A simulated sensor inside the driver (`-b sim`), with a script and
  a control file for air changes and faults.
- `rht-cat`, a client that prints records and runs the commands.
- `rht-check`, a tool that checks the I2C bus and the sensor through the
  driver's own code.
- Recovery: when the sensor stops answering, the driver goes to
  `RECOVERY`, brings it up again on every tick, flags the first record
  afterwards `RHT_REC_RESTART` and notices a swapped sensor by its
  serial number. Failure log lines are limited per kind.
- `config/plms.conf.example`, a `plms` component that starts the
  driver again whenever it ends.
- `docs/architecture.md`, `docs/testing.md` and
  `docs/hardware-setup.md`.

[unreleased]: https://github.com/rahuljeyaraj/qnx-sht4x/commits/main
