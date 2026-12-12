<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Hardware setup

The driver talks to the SHT4x over I2C and uses no other pin: the
sensor has no interrupt or reset line. This page describes the wiring
of Adafruit's SHT40 board to a Raspberry Pi 4 Model B, and what the Pi
must run. The checks on the wired sensor are in
[testing.md](testing.md#the-sensor).

Turn the Pi off before changing any wires, and connect GND first.

## Adafruit SHT40 board (4885)

The board carries an SHT40, a 3.3 V regulator, level shifters, and
10 kΩ pull-ups on SCL and SDA, so it works with 3.3 V and 5 V logic. Its
pins are VIN, 3V, GND, SCL and SDA, and it has a STEMMA QT socket with
the same signals. The sensor's address is 0x44 and cannot be changed on
this board.

It connects to the Pi's I2C1 pins. On a breadboard, put the 3.3 V, GND,
SCL and SDA of the Pi on four rows, and connect the board and any other
I2C device to those rows:

| Board pin | Connect to |
|---|---|
| VIN | Pi header pin 17 (3.3 V) |
| GND | Pi header pin 9 (GND) |
| SCL | Pi header pin 5, GPIO3 (SCL1) |
| SDA | Pi header pin 3, GPIO2 (SDA1) |
| 3V | nothing |

- **3V is an output** of the board's regulator. Leave it unconnected.
- **VIN to 3.3 V, not 5 V.** The board takes either, but Adafruit
  says to power it at the logic level of the board it talks to, and
  the Pi's pins are 3.3 V.
- **Pi pins 2 and 4 are 5 V**, next to pins 1 and 3. Nothing goes to
  them.

Instead of four jumper wires, a STEMMA QT cable with male header pins
on one end (such as Adafruit 4209) fits the board's socket. Adafruit's
STEMMA QT cables use these colours:

| Wire | Signal | Connect to |
|---|---|---|
| red | power | 3.3 V row (Pi pin 17) |
| black | GND | GND row (Pi pin 9) |
| blue | SDA | SDA row (Pi pin 3) |
| yellow | SCL | SCL row (Pi pin 5) |

Check the colours against the board's printed pin names before
powering up: other makers' cables may differ.

## Sharing I2C1

I2C1 can be shared with other devices whose addresses differ from 0x44,
such as an ASM330LHH IMU (0x6a or 0x6b), a GT911 touch controller (0x5d)
or a TLV320AIC3104 codec (0x18). The driver sends only to the address
given with `-a`, never the I2C general call reset, which would reset
every device on the bus that listens to it (SHT4x datasheet, section
4.8).

- **Pull-ups:** the board's 10 kΩ pull-ups are in parallel with the
  Pi's own pull-ups and those of other boards on the bus. Together they
  must stay strong enough for the bus speed and weak enough for the
  devices to pull the lines low; the I2C bus specification gives the
  limits.
- **Heater current:** at 200 mW the heater draws up to 100 mA from the
  sensor's supply (SHT4x datasheet, Table 4), here through the board's
  regulator from the shared 3.3 V row. If the supply sags, the sensor
  may reset (section 4.9), and so may other devices on the same row.

The driver has run next to the drivers of an ASM330LHH, a GT911 and a
TLV320AIC3104 on one bus. Heater pulses have not been tested there yet.

## What the Pi must run

- `i2c-bcm2711`, the I2C driver, providing `/dev/i2c1`.
- A user in the group that owns `/dev/i2c1` (`i2c` on the QNX SDP 8.0
  Quick Start Target Image for the Raspberry Pi 4, where the I2C driver
  starts at boot). The driver drops to that user with `-U` after
  attaching its path ([usage.md](usage.md#starting-the-driver)).

The driver leaves the I2C bus speed as the I2C driver was started,
since other devices on the bus share it. The SHT4x works at standard,
fast and fast-mode plus speeds (SHT4x datasheet, section 4.1).
