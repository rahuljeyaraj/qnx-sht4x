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

The results are `build/aarch64le/rht-sht4x`, the driver, and
`build/aarch64le/rht-check`, a tool for bringing the sensor up. The
build copies the driver's usage text into the binary, so
`use rht-sht4x` on the target lists the options. `make clean` removes
`build/`, and `make help` lists the targets.

## Run the host tests

The unit conversions and, later, the rest of the sensor code are plain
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

This version attaches `/dev/rht0` but does not access the sensor yet:
`read()` blocks until the client is interrupted.

Attaching a path needs root, so start the driver as root and give it,
with `-U`, the user and groups to run as once the path is attached.
Copy `rht-sht4x` to the target and, as root:

```sh
./rht-sht4x -U <uid>:<gid>[,<gid>...] &
```

`id` shows the IDs of a user. The driver runs in the foreground, logs a
start line with its version to the system log (`slog2info`) and to
standard error, and stops on SIGTERM, SIGINT or SIGHUP. Stop it with
`kill <pid>`. `/dev/rht0` disappears when it stops, and a client
blocked in `read()` gets `ENODEV`.

`-n` attaches another path and `-m` sets its permissions (default
`0644`: everyone may read). See `use rht-sht4x`.
