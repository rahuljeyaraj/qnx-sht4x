<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Testing

The driver is tested at two levels: host tests on the build machine,
against a simulated SHT4x, and checks on the Raspberry Pi 4 with the
check tool `rht-check` and the client `rht-cat`. Each check below says
what passes.

## Host tests

The sensor code, Sensirion's driver and the simulated sensor are plain
C99. They are tested with gcc on the build machine:

```sh
make check
```

On Windows, run it in WSL: `wsl make -C /mnt/c/<path>/qnx-sht4x check`.
CI runs the same tests with the address and undefined-behaviour
sanitizers:

```sh
make -C tests check CC=gcc CFLAGS="-Wall -Wextra -Werror -fsanitize=address,undefined -g"
```

**Pass:** every test program prints only `ok` lines and `make` exits
with status 0.

They cover the unit conversions against exact values, the adapter to
Sensirion's driver with the bytes of every command, the simulated
sensor itself, the bring-up, measurement and heater sequences with the
heater guard, the record ring, the state machine, the options, the
simulated backend that `-b sim` uses, and the sensor thread's event
handling with recovery from every fault the simulated sensor can make
([architecture.md](architecture.md#tests)).

## On the Pi

Copy `rht-sht4x`, `rht-cat` and `rht-check` from `build/aarch64le/` to
a directory on the Pi and make them executable. Start the driver as
root, dropping to a normal user, and note its pid:

```sh
./rht-sht4x -U <uid>:<gid>,<i2c gid> &
```

Run `rht-cat` as that user unless the table says root. "Summary" is
the line `rht-cat` prints at the end; "log" is what the driver writes
to its standard error and the system log. Stop the driver with
`kill <pid>`.

## Starting and options

These checks need no sensor. The bad options stop the driver before it
touches the bus.

| Check | Pass |
|---|---|
| `./rht-sht4x` as the normal user | `attach /dev/rht0: Operation not permitted (start as root, or with a security policy's type that has the pathspace ability)`; exit status 1; no `/dev/rht0` |
| bad options, one at a time: `-x`, `-m 999`, `-U 0:0`, `-a 0x46`, `-r 99`, `-p fast`, `-q 100`, `-P 0`, `-s <file>` without `-b sim`, an extra argument | one line naming the option and the values it takes, then `see "use rht-sht4x"`; exit status 1 |
| `use rht-sht4x`, `use rht-cat` | the usage text, listing the options of [usage.md](usage.md) |
| as root: `-b sim -U <uid>:<gid> -m 0444` | `ls -l /dev/rht0` shows `cr--r--r--`, owner `root root`; `pidin` shows the driver's threads with the `-U` user |
| as root: `-b sim -U <uid>:<gid> -P 255` | log: `sensor thread at priority 255: Operation not permitted`; exit status 1; no `/dev/rht0` |

## /dev/rht0 on the simulated sensor

These checks run the whole driver with the simulated sensor in place
of the I2C bus, so they need nothing wired. Start the driver with
`-b sim -c ./ctl` added.

| Check | Pass |
|---|---|
| `ls -l /dev/rht0`, `pidin` | `crw-r--r--`, owner `root root`; the driver's threads run as the `-U` user |
| `rht-cat -n 5` | 5 records at 25 °C and 50 %RH; summary: seq gaps 0, LOST 0 |
| `rht-cat -i` | backend `sim`, serial `0x0a06087a`, every 1000 ms, high precision |
| two `rht-cat -n 4` at once | both print the same sequence numbers |
| `rht-cat -w -n 3` | 3 records; the summary counts select wake-ups |
| as root: `rht-cat -C 200,high` while an `rht-cat` reads | `configuration changed`; the reader's next record carries `CONFIG` |
| `rht-cat -C 200,high` as the normal user | `SET_CONFIG: Operation not permitted` |
| as root: `rht-cat -H 200,1000`, then at once `rht-cat -H 20,100` | the first prints a `HEATED` record; the second gets `HEATER: Resource temporarily unavailable` |
| as root: `rht-cat -H 200,1000 &`, then at once `rht-cat -C 500,low` | the second gets `SET_CONFIG: Resource busy`; the first prints its `HEATED` record and exits with status 0 |
| a client that opens `/dev/rht0` with `O_NONBLOCK` and arms `ionotify()` for input (`_NOTIFY_ACTION_POLLARM`, `_NOTIFY_COND_INPUT`) with a pulse event | no condition met at first, and the pulse comes with the next record; armed again with records waiting, it reports input at once; after reading them all, `read()` fails with `EAGAIN`, and the next record sends the pulse again |
| `timeout 3 rht-cat` with the driver started with `-r 10000` | returns after the timeout: the blocked read was unblocked |
| SIGTERM with an `rht-cat` blocked and an `rht-cat -w` waiting | the blocked one: `read: No such device`; the `-w` one returns too; `/dev/rht0` is gone; the driver exits with status 0 |

### Faults and recovery

Start the driver as above with an `rht-cat` reading as the normal
user. For each fault, run `rht-cat -s`, write the line to the control
file, wait a few seconds until the driver has read it and acted, and
run `rht-cat -s` again.

| Fault | Pass |
|---|---|
| `echo "0 nack 3" > ctl` | log: three `measurement failed: … at the write` lines, `RECOVERY: 3 measurements in a row failed in the simulator: …`, then `RUN: sensor running …`; `recoveries` one more, `i2c_errors` 3 more |
| `echo "0 mute 5000" > ctl` | log: three `measurement failed` lines, one `RECOVERY` line for the whole outage, then `RUN`; `recoveries` one more |
| `echo "0 crc 1" > ctl` | no log line, no change of state; `crc_errors` one more; no record missing |
| `echo "0 crc 5" > ctl` | log: two `measurement failed: bad CRC` lines; state stays `RUN`; `crc_errors` 5 more |
| `printf '0 swap 0x12345678\n0 power\n' > ctl` | nothing changes: the sensor answers throughout, and its serial number is read only at a bring-up |
| `printf '0 mute 3500\n0 swap 0x0badcafe\n' > ctl` | log: `RECOVERY`, `sensor changed: serial 0x0badcafe, was …`, `RUN: … serial 0x0badcafe`; `sensor_changes` one more; `rht-cat -i` shows the new serial |
| `echo "0 busy 2000" > ctl` | log: two `measurement failed: … at the write` lines; state stays `RUN` |
| as root `rht-cat -C 200,high`, then `echo "0 busy 2000" > ctl` | log: three `measurement failed` lines, `RECOVERY`, then `RUN`: the simulated sensor takes the bring-up's soft reset, which ends the busy state |
| after all of them, stop the reader with Ctrl-C | summary: seq gaps 0, LOST 0; one record flagged `RESTART` after each `RECOVERY` |

## The sensor

These checks need the SHT40 board on I2C1, at address 0x44, wired as
in [hardware-setup.md](hardware-setup.md).

### The sensor, with rht-check

| Check | Pass |
|---|---|
| `rht-check probe` | the serial number, CRC ok |
| `rht-check measure high`, `medium`, `low` | a plausible temperature and humidity for each, no CRC error |
| `rht-check -a 0x45 probe` | `no SHT4x at 0x45 on /dev/i2c1` |

### The driver on the sensor

Start the driver without `-b` and `-c`.

| Check | Pass |
|---|---|
| `rht-cat -n 5`, `rht-cat -i`, `rht-cat -s` | 5 records near room temperature and humidity; the info shows backend `i2c`, the bus and the sensor's serial number; state `RUN`, `i2c_errors 0` |
| as root: `rht-cat -C 500,medium` while an `rht-cat` reads, then `rht-cat -C 99,medium` | `configuration changed`; the reader's next record carries `CONFIG`, then records every 500 ms; the second gets `SET_CONFIG: Invalid argument` |
| as root: `rht-cat -H 20,100`, then at once again | the first prints a `HEATED` record warmer than the record before; the second gets `HEATER: Resource temporarily unavailable` |
| as root: `rht-cat -H 20,1000`, and SIGTERM to the driver while the pulse runs | `rht-cat` prints the `HEATED` record and exits with status 0; the log has `heater pulse: 20 mW, 1000 ms`, then the stop; a blocked reader gets `read: No such device`; the driver exits with status 0 and `/dev/rht0` is gone |
| the driver started with `-a 0x45` | `/dev/rht0` is there; log: one line `RECOVERY: the sensor does not answer at 0x45 on /dev/i2c1: …` and no more; `rht-cat -s`: state `RECOVERY`, `i2c_errors` growing; `timeout 2 rht-cat` returns with 0 records; SIGTERM: exit status 0, `/dev/rht0` gone |

The heater checks heat the sensor. Leave at least 10 s between them,
and do not run them while the air is above 65 °C ([usage.md](usage.md#the-heater)).

### Long run, precisions and periods

Start the driver as above, with the options the table gives, and stop
it after each check.

| Check | Pass |
|---|---|
| default options, `rht-cat` reading for 30 minutes | summary: seq gaps 0, LOST 0; `rht-cat -s`: state `RUN`, `i2c_errors 0`, `crc_errors 0`, `recoveries 0`; the values stay near room temperature and humidity and change only slowly |
| `-p medium`, `-p low`, each with `rht-cat -n 10` | `rht-cat -i` and the start line show the precision; one record per second; summary: seq gaps 0, LOST 0; `i2c_errors 0`, `crc_errors 0` |
| `-r 100` with `rht-cat -n 50`, `-r 60000` with `rht-cat -n 3` | one record per period; summary: seq gaps 0, LOST 0; `i2c_errors 0`, `crc_errors 0` |

### The heater at each power

Start the driver with `-r 100`, so that the records after each pulse
show how the sensor cools, and keep an `rht-cat` reading. Run the
pulses as root in this order:

| Check | Pass |
|---|---|
| `rht-cat -H 20,100`, then at once again | the first prints a `HEATED` record warmer than the records before; the second gets `HEATER: Resource temporarily unavailable` |
| 15 s later, `rht-cat -H 110,100` | a `HEATED` record warmer than the 20 mW one |
| 15 s later, `rht-cat -H 200,100` | a `HEATED` record warmer again, and far below the sensor's limit of 125 °C (SHT4x datasheet, section 4.9) |
| 11 s later, `rht-cat -H 20,1000` | a `HEATED` record warmer than the records before |
| the reader, after all of them | after each pulse, the records of the next 10 s (30 s after the 1000 ms pulse) are `HEATED`; the temperature falls back within seconds; the humidity reads below the air's for about 10 s and comes back; the later records are not flagged and show the air again; summary: seq gaps 0, LOST 0; `rht-cat -s`: `heater_pulses 4`, `read_retries 0`, `i2c_errors 0` |

### Stopped, killed, and run under plms

| Check | Pass |
|---|---|
| SIGTERM with an `rht-cat` blocked and an `rht-cat -w` waiting | the blocked one: `read: No such device`; the `-w` one wakes, then `read: No such process`; `/dev/rht0` is gone |
| `kill -KILL <pid>` with an `rht-cat` blocked and an `rht-cat -w` waiting | the blocked one: `read: No such process`; `/dev/rht0` is gone; the `-w` one keeps waiting until it is stopped ([README](../README.md#known-limitations)) |
| `rht-cat` while the driver is not running | `/dev/rht0: No such file or directory` |
| [config/plms.conf.example](../config/plms.conf.example), its `command` pointing at the driver | `plms -d <file>` exits with status 0 |
| the driver under plms, started as root with `plms -s rht <file>` | `pidin` shows the driver running as the `-U` user; `rht-cat -n 2` reads |
| under plms, `kill -SEGV <pid>` twice while the normal user runs `rht-cat -n 3` in a loop | a new pid after each kill; each kill fails one `rht-cat` (`No such file or directory` or `read: No such process`), the next ones read again |
| stop plms, then the driver by its pid | the driver keeps running when plms stops; after its own SIGTERM `/dev/rht0` is gone |

### With a security policy

The first checks need one rule, compiled on the build machine with
`secpolcompile -o policy.bin policy.txt`:

```
mount_point 1000:1001 { u::rw g::r u:99:rw } /dev/rht0;
```

On the Pi, as root, link the compiled policy before the driver starts,
with `ln -sPf <dir>/policy.bin /proc/boot/secpol.bin`. Keep the `-P`. It
makes a link in memory, which `rm /proc/boot/secpol.bin` takes away
again. Nothing is pushed.

| Check | Pass |
|---|---|
| `getfacl /dev/rht0` | owner 1000 and group 1001, by number or by name; `user::rw-`, `user:99:rw-`, `group::r--`, `other::---`; log: `/dev/rht0 mode 0660` |
| `on -u 99:99 rht-cat -C 1000,high` | `configuration changed: every 1000 ms, high precision` |
| `on -u 98:98 rht-cat -n 1` | `/dev/rht0: Permission denied` |

The other checks need a policy in force, with the types that
[usage.md](usage.md#running-with-a-security-policy) describes. Run
`rht-cat` as root.

| Check | Pass |
|---|---|
| `on -T <type> -u <uid>:<gid>,<i2c gid> ./rht-sht4x` | log: `security policy: changed type after start-up`; `pidin -f an_U` shows the derived type and the user; `rht-cat -n 4` reads, `rht-cat -H 20,100` prints a `HEATED` record; SIGTERM: exit status 0 |
| `on -T <type> ./rht-sht4x -U <uid>:<gid>,<i2c gid>` | the same log line and derived type; `rht-cat -n 4` reads; SIGTERM: exit status 0 |
| a type from which the policy derives none with the name `run` | the driver runs with the type it was started with |
| a type without the `allow_attach` rule | `attach /dev/rht0: Permission denied (the security policy has no allow_attach rule for it)`; exit status 1; no `/dev/rht0` |
| a type without the `pathspace` ability | `attach /dev/rht0: Operation not permitted (start as root, or with a security policy's type that has the pathspace ability)`; exit status 1; no `/dev/rht0` |

### Before a release

A short run of the checks above, with the release build on the
sensor: start the driver with its defaults, then

| Check | Pass |
|---|---|
| `rht-cat -n 10`, `rht-cat -i`, `rht-cat -s` | 10 records near room temperature and humidity, summary: seq gaps 0, LOST 0; the info shows the release's driver version, backend `i2c` and the serial number; state `RUN`, `i2c_errors 0`, `crc_errors 0` |
| as root: `rht-cat -H 20,100` | a `HEATED` record warmer than the record before; log: `heater pulse: 20 mW, 100 ms`; `heater_pulses 1` |
| as root: `rht-cat -C 500,medium`, then `rht-cat -C 500,low` | `configuration changed` each time; the next record carries `CONFIG`, then records come every 500 ms; `rht-cat -i` shows `every 500 ms, low precision` |
| SIGTERM | log: `software termination signal: stopped`; exit status 0; `/dev/rht0` is gone |

### Not tested yet

- Pulling the sensor board's power while the driver runs, and putting
  it back. Expected: `RECOVERY`, then `RUN` with `RESTART` on the next
  record, and no restart of the driver.
- Breathing on the sensor for 5 s while `rht-cat` reads. Expected: the
  humidity rises within a few records, then falls back.
- The driver and another device's driver on I2C1 at the same time, for
  example an ASM330LHH IMU driver, each read by its own client, also
  with a 200 mW heater pulse. Expected: both run with 0 I2C errors and
  no lost records.
