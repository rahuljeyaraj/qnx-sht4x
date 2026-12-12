<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Building

The driver is a resource manager, `rht-sht4x`, built with `qcc` from
your own QNX Software Development Platform (SDP) 8.0 installation. This
repository contains no SDP files.

## What you need

- QNX SDP 8.0.
- A shell to run the SDP's environment script and `make`: Git Bash on
  Windows, or a shell on Linux.
- For the host tests only: gcc and GNU make on Linux, or in WSL on
  Windows. The host tests need no SDP.

Keep the SDP in a path without spaces.

## Build the driver

```sh
source <sdp>/qnxsdp-env.sh
make
```

`qnxsdp-env.sh` sets `QNX_HOST` and `QNX_TARGET` and puts `qcc` and the
SDP's `make` on the `PATH`. Without it, `make` stops and says so.

The results are `build/aarch64le/rht-sht4x`, the driver,
`build/aarch64le/rht-check`, a tool for bringing the sensor up, and
`build/aarch64le/rht-cat`, a client of the driver. The build copies the
usage text of the driver and of `rht-cat` into the binaries, so
`use rht-sht4x` on the target lists the options. `make clean` removes
`build/`, and `make help` lists the targets.

The driver links with `libslog2` and `libsecpol`, so the target needs
both shared libraries. The Quick Start Target Image has them.

## Run the host tests

The sensor code, the option checks and the simulated sensor are plain
C99 and are tested on the build machine, so the tests need no hardware:

```sh
make check
```

On Windows, run it in WSL:

```sh
wsl make -C /mnt/c/<path>/qnx-sht4x check
```

CI runs the same tests with sanitizers:

```sh
make -C tests check CC=gcc CFLAGS="-Wall -Wextra -Werror -fsanitize=address,undefined -g"
```

## Check the sensor

`rht-check` talks to the sensor through the driver's own code. Run it
on the target as a user that may open the I2C device (on the
Raspberry Pi image, a member of the `i2c` group), with the driver
stopped:

```sh
./rht-check probe            # the serial number
./rht-check measure low      # one measurement (high, medium or low)
./rht-check -a 0x45 probe    # no SHT4x there, so it fails with EIO
```

Each check prints a `pass:` or `FAIL:` line, and the exit status is 0
only if all passed. The bus is shared with other devices, so
`rht-check` talks only to the SHT4x addresses 0x44 and 0x45. `info`
shows what the I2C driver reports, `reset` sends a soft reset, `busy`
shows how the sensor answers while it measures, and `events` checks
the driver's timers and the transfers it refuses before the bus.
`heater 20 100` runs one 20 mW, 100 ms heater pulse through the
driver's heater guard and checks that a second one at once is refused.
The guard knows only the pulses of one run, so leave the heater alone
for a while before the next run (`rht-check` with no arguments says
how long).

## Try the driver

Copy `rht-sht4x` and `rht-cat` to the target. Attaching a path needs
root, so start the driver as root and give it, with `-U`, the user and
groups to run as once the path is attached; the user needs the `i2c`
group:

```sh
./rht-sht4x -U <uid>:<gid>,<i2c gid> &
```

`id` shows the IDs of a user. Then, as any user:

```sh
./rht-cat -n 5      # five records
./rht-cat -i        # what the driver runs on, with the serial number
./rht-cat -s        # its counters
```

Without the sensor, `-b sim` runs the driver on a simulated SHT4x.
Stop the driver with `kill <pid>`: `/dev/rht0` disappears, and a client
blocked in `read()` gets `ENODEV`. [usage.md](usage.md) describes the
options, the records, the `devctl()` commands and the heater.
