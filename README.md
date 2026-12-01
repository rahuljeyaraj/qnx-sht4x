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

Nothing in this table is tested yet. The table will list the SDP version
and BSP build each release was tested with.

## Building

Build instructions will follow with the first source code. You will need
your own QNX SDP 8.0 installation: this repository contains no QNX SDP
files, and releases are source only.

## Licence

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Every
file states its copyright and licence in SPDX form, checked with
[REUSE](https://reuse.software/).

## Contributing

Bug reports, questions and patches are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Report security problems
privately as described in [SECURITY.md](SECURITY.md). Everyone taking
part follows the [Code of Conduct](CODE_OF_CONDUCT.md).
