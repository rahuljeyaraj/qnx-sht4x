<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# qnx-sht4x

A temperature and humidity driver for QNX 8.0. It runs a Sensirion
SHT4x sensor over I2C, and offers its data to applications as a QNX
resource manager at `/dev/rht0`. Applications `open()` the device,
`read()` timestamped temperature and relative humidity records, wait
for them with `select()` or `poll()`, and use `devctl()` to set the
measurement period and precision. The sensor's built-in heater can be
pulsed through a `devctl()` that keeps to the heater's duty and
temperature limits. The driver recovers by itself from bus errors and
a sensor that stops answering, and it can run under `plms`.

The SHT40, SHT41 and SHT45 share one command set. The driver has run
with an SHT40 on Adafruit's sensor board.

## Status

0.1.0 is the first release. The sensor code is tested on the build
machine against a simulated SHT4x, and the whole driver has run on the
Raspberry Pi 4, both with that simulated sensor built in (`-b sim`) and
with a real SHT40.

The versions follow [Semantic Versioning](https://semver.org/). What
they cover: the driver's options and path, the records, `devctl()`
commands and structures in [include/rht.h](include/rht.h), and the
supported SDP and board. Until 1.0 these may still change between minor
versions; [CHANGELOG.md](CHANGELOG.md) says what changed.

## Supported hardware

| Part | Supported |
|---|---|
| Board | Raspberry Pi 4 Model B, I2C1 |
| OS | QNX Software Development Platform (SDP) 8.0 |
| Sensor | Sensirion SHT40 on I2C, address 0x44 |
| Sensor board | Adafruit 4885 (SHT40 breakout with STEMMA QT) |

Tested with: QNX SDP 8.0 and the QNX SDP 8.0 Quick Start Target Image
for the Raspberry Pi 4, on a Raspberry Pi 4 Model B, with an SHT40 on
the Adafruit 4885 board and with the simulated sensor. Wiring:
[docs/hardware-setup.md](docs/hardware-setup.md).

## Quick start

Wire the sensor as in [docs/hardware-setup.md](docs/hardware-setup.md),
build as in [docs/build.md](docs/build.md), and copy `rht-sht4x` and
`rht-cat` to the Pi. Start the driver as root; it drops to the user and
groups given with `-U` once `/dev/rht0` is attached, and that user needs
the `i2c` group:

```sh
./rht-sht4x -U <uid>:<gid>,<i2c gid> &
./rht-cat -n 1
```

```
23343.430914444          3 -                +28.025 C  +74.266 %RH
```

A record line is the time in seconds, the sequence number, the flags,
the temperature and the relative humidity; the line above comes from
an SHT40 in room air. Without `-n`, `rht-cat` prints one line a second
until it is stopped. With nothing wired, add `-b sim` to run the driver
on the simulated sensor instead. Stop the driver with `kill <pid>`.

## Building

See [docs/build.md](docs/build.md). You need your own QNX SDP 8.0
installation: this repository contains no QNX SDP files, and releases
are source only. `make check` runs the host tests, which need no SDP.

## Usage

[docs/usage.md](docs/usage.md) describes the options, the records, the
`devctl()` commands, the heater and its guard, `rht-cat`, the simulated
sensor, the states, running with a security policy and under `plms`, and
what clients see when the driver restarts. The other documents:

- [docs/hardware-setup.md](docs/hardware-setup.md): wiring, sharing
  I2C1, and what the Pi must run.
- [docs/build.md](docs/build.md): building, the host tests, and the
  check tool `rht-check`.
- [docs/architecture.md](docs/architecture.md): how the driver is put
  together, and how it finds faults and recovers.
- [docs/testing.md](docs/testing.md): the host tests and the checks on
  the Pi, each with what passes.

## Known limitations

- It has run on one SHT40, on the Adafruit 4885 board, alone on I2C1 and
  next to the drivers of an ASM330LHH, a GT911 and a TLV320AIC3104 on the
  same bus. Heater pulses have not been tested on a shared bus.
- The SHT41 and SHT45 have the same commands but have not been tested,
  nor has a part at address 0x45.
- The Raspberry Pi 4 Model B is the only board it has run on.
- One sensor per driver process: Sensirion's driver keeps the sensor's
  address in its own state. For a second sensor, run a second driver
  with its own `-d`, `-a` and `-n` (for example `/dev/rht1`).
- The heater guard remembers the pulses of the running driver only.
  After a restart it allows a pulse at once, even right after one the
  driver before ran; wait the guard's time yourself
  ([docs/usage.md](docs/usage.md#the-heater)).
- Records after a heater pulse are flagged `RHT_REC_HEATED` for 10 s
  after a 100 ms pulse and 30 s after a 1000 ms pulse. The 30 s come
  from a model fitted to pulses of 20, 110 and 200 mW for 100 ms and
  20 mW for 1000 ms; 110 and 200 mW pulses of 1000 ms have not been run
  on the sensor.
- The serial number is read only when the driver brings the sensor up.
  A sensor swapped without three measurements failing in between, which
  a long period makes possible, is not noticed until the next bring-up.
- After the driver restarts, clients must open `/dev/rht0` again, and
  sequence numbers start again
  ([docs/usage.md](docs/usage.md#what-clients-see-when-the-driver-restarts)).
- A client waiting in `select()` or `poll()` is woken when the driver
  stops, but not when it is killed or crashes. Give `select()` a
  timeout and open the path again if the descriptor fails.
- The thread that talks to the sensor starts after the driver has
  dropped to the `-U` user, so `-P` takes only a priority that user may
  use. A higher one stops the driver with
  `sensor thread at priority <n>: Operation not permitted`.
- Pulling the sensor's power while the driver runs has not been tried
  ([docs/testing.md](docs/testing.md#not-tested-yet)).

## Related work

QNX's Raspberry Pi hardware component samples include
`temp-humidity-sht3x`, a program for Sensirion's SHT3x sensors.

QNX's sensor service was looked at as a second way to offer the data.
Its data formats (`sensor_format_t` in `sensor_api.h`, from the SDP
package `sf.sensor`) have none for temperature or humidity, so the
driver has no plug-in for it; applications read `/dev/rht0`.

## Licence and provenance

Apache License 2.0, except for Sensirion's files in `sensirion/`
(below). See [LICENSE](LICENSE) and [NOTICE](NOTICE). Every file states
its copyright and licence in SPDX form or in [REUSE.toml](REUSE.toml),
checked with [REUSE](https://reuse.software/).

The SHT4x command and CRC functions in [sensirion/](sensirion/) are
Sensirion's driver,
[embedded-i2c-sht4x](https://github.com/Sensirion/embedded-i2c-sht4x),
under the BSD 3-Clause License ([sensirion/LICENSE](sensirion/LICENSE)).
They are kept exactly as Sensirion publishes them, at tag `1.1.0`
(commit `8e16a39`), and are never edited here: fixes go to Sensirion.
The rest of the driver calls them and gives them its own I2C functions.

Everything else is our own. The QNX I2C, pulse and timer code in
`src/rht_qnx.c` and the test harness in `tests/` are adapted from the
author's [qnx-asm330lhh](https://github.com/rahuljeyaraj/qnx-asm330lhh)
driver, under the same licence. The simulated sensor in `sim/` is
written from the SHT4x datasheet, not from Sensirion's code or the
driver's; only its heater model is fitted to readings of a real SHT40.
Apart from Sensirion's driver, no code comes from other drivers for
this sensor.

## Contributing

Bug reports, questions and patches are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Report security problems
privately as described in [SECURITY.md](SECURITY.md). Everyone taking
part follows the [Code of Conduct](CODE_OF_CONDUCT.md).
