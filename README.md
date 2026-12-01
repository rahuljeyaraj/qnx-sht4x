<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# qnx-sht4x

A temperature and humidity driver for QNX 8.0. It runs the Sensirion
SHT4x sensor (SHT40, SHT41 and SHT45) over I2C, and offers its data to
applications as a QNX resource manager at `/dev/rht0`. Applications
`open()` the device, `read()` timestamped temperature and relative
humidity records, and set the measurement period and precision with
`devctl()`. The sensor's built-in heater can be pulsed through a
guarded `devctl()`. The first target is the Raspberry Pi 4 Model B with
the Adafruit SHT40 sensor board.

## Status

In development. The driver is not usable yet. Options, file names and
the source layout will change without notice until the first release.

## Planned supported hardware

| Part | Planned support |
|---|---|
| Board | Raspberry Pi 4 Model B, I2C1 |
| OS | QNX Software Development Platform (SDP) 8.0 |
| Sensor | Sensirion SHT4x on I2C, address 0x44 |
| Sensor board | Adafruit 4885 (SHT40 breakout with STEMMA QT) |

Tested with: QNX SDP 8.0 and the QNX SDP 8.0 Quick Start Target Image
for the Raspberry Pi 4, on a Raspberry Pi 4 Model B, with an SHT40 on
the Adafruit 4885 board and with the simulated sensor. Wiring:
[docs/hardware-setup.md](docs/hardware-setup.md).

## Building

See [docs/build.md](docs/build.md). You need your own QNX SDP 8.0
installation: this repository contains no QNX SDP files, and releases
are source only.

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
(commit `8e16a39`), and are never edited here. Fixes go to Sensirion.

## Contributing

Bug reports, questions and patches are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Report security problems
privately as described in [SECURITY.md](SECURITY.md). Everyone taking
part follows the [Code of Conduct](CODE_OF_CONDUCT.md).
