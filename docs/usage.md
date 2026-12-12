<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Using the driver

`rht-sht4x` is a QNX resource manager. It owns the sensor and offers
its data at a path, `/dev/rht0` by default. Applications `open()` the
path, `read()` timestamped temperature and humidity records, wait for
them with `select()` or `poll()`, and use `devctl()` to read the
driver's state, change the measurement period and precision, and run a
heater pulse. `rht-cat` is a ready-made client.

The interface is in [include/rht.h](../include/rht.h). It is the only
file an application needs.

## Starting the driver

Attaching a path needs root, so start the driver as root and give it,
with `-U`, the user and groups to run as once the path is attached. The
user needs the `i2c` group to reach the sensor:

```sh
rht-sht4x -U <uid>:<gid>,<i2c gid> &
```

`id <user>` shows the IDs. Without `-U` the driver stays root and says
so in the log. With a QNX security policy the driver needs no root
([Running with a security policy](#running-with-a-security-policy)).

The driver runs in the foreground, logs to the system log (`slog2info`)
and to standard error, and stops on SIGTERM, SIGINT or SIGHUP. Stop it
with `kill <pid>`.

The first log lines name the sensor, what the driver measures, and the
sensor's serial number once it has answered, for example:

```
rht-sht4x: SHT4x at 0x44 on /dev/i2c1, every 1000 ms, high precision, /dev/rht0, driver 0.1.0
rht-sht4x: /dev/rht0 mode 0644, running as uid 1000 gid 1000
rht-sht4x: RUN: sensor running at 0x44 on /dev/i2c1, serial 0x0a06087a
```

If the sensor does not answer, the driver still attaches the path,
logs why and tries again every second; readers block until records
come (see [States](#states)).

## Options

`use rht-sht4x` prints the same list. A bad option stops the driver
with a message naming it and the values it takes.

| Option | Default | Meaning |
|---|---|---|
| `-b backend` | `i2c` | `i2c`, or `sim` for the simulated sensor (below) |
| `-d path` | `/dev/i2c1` | I2C device, at most 31 characters |
| `-a addr` | `0x44` | I2C address: `0x44` or `0x45` |
| `-r ms` | `1000` | time between measurements, 100 to 3600000 |
| `-p prec` | `high` | measurement precision: `high`, `medium` or `low` |
| `-s file` | | `sim` only: script of air changes and faults, played from the start |
| `-c file` | | `sim` only: control file, read once a second and then deleted |
| `-n path` | `/dev/rht0` | path to attach |
| `-m mode` | `0644` | permissions of the path, octal, unless a security policy sets them |
| `-q n` | `256` | records kept for the readers: a power of two, 16 to 65536 |
| `-U uid:gid[,gid...]` | | user, group and supplementary groups to run as |
| `-P prio` | `15` | priority of the thread that talks to the sensor, 1 to 255 (below) |
| `-v` | | more log output; repeat for more |

The precisions are the sensor's three measurement commands (SHT4x
datasheet, Table 8): lower precision measures faster and repeats a
little less exactly.

The thread that talks to the sensor starts after the driver has
dropped to the `-U` user, so `-P` must be a priority that user may use.
A higher one stops the driver at start-up with
`sensor thread at priority <n>: Operation not permitted`, and the path
goes again.

The node belongs to the user the driver is started as, which is root
when it is started as above. With the default mode `0644` everyone may
read. Changing the period or the precision and running a heater pulse
need a file descriptor opened for writing, which only that user and root
can get.

## Records

`read()` returns whole records of `struct rht_record`, 32 bytes each:

| Field | Meaning |
|---|---|
| `t_ns` | `CLOCK_MONOTONIC` in nanoseconds: when the measurement command was sent, plus the sensor's typical measurement time for the precision (SHT4x datasheet, Table 5) |
| `seq` | sequence number: one more for each record the driver makes |
| `t_ticks`, `rh_ticks` | the sensor's own output words |
| `t_mc` | temperature in milli-degrees Celsius |
| `rh_mpct` | relative humidity in milli-percent, not clamped |
| `flags` | see below |
| `precision` | `RHT_PREC_HIGH`, `_MEDIUM` or `_LOW` |

The values come from the formulas of SHT4x datasheet section 4.6,
rounded to the nearest unit. The humidity formula can give values below
0 % or above 100 %; the record keeps them, flagged, so an application
can clamp them itself as the datasheet advises. Flags:

| Flag | Meaning |
|---|---|
| `RHT_REC_LOST` | records were lost just before this one: this reader fell more than the ring behind |
| `RHT_REC_HEATED` | the result of a heater pulse, or a record made in the 10 s after a 100 ms pulse or the 30 s after a 1000 ms pulse, while the sensor still reads off; the datasheet's specifications do not hold for these (section 4.9) |
| `RHT_REC_CLAMPED` | the humidity lies outside 0 to 100 % |
| `RHT_REC_CONFIG` | first record after a change of period or precision |
| `RHT_REC_RESTART` | first record after the driver brought the sensor up again |

## Reading

- A buffer must hold at least one record (32 bytes; less gets `EINVAL`,
  and a read of 0 bytes returns 0). A read returns as many whole
  records as fit and are there, up to 256.
- With no records waiting, `read()` blocks until there are. With
  `O_NONBLOCK` it fails with `EAGAIN` instead; `select()`, `poll()` and
  `ionotify()` report the descriptor readable when it has records.
- A new descriptor starts at the newest record: it sees what the sensor
  measures from then on, not a backlog. `DCMD_RHT_FLUSH` moves it there
  again.
- Every descriptor has its own position. The driver keeps the last `-q`
  records; a reader that falls further behind skips to the oldest one
  kept, which is flagged `RHT_REC_LOST` for that reader only. The other
  readers are not affected.
- A signal or a timeout ends a blocked `read()` with `EINTR`. Closing
  the descriptor from another thread ends it with `EBADF`.
- When the driver stops, a blocked `read()` fails with `ENODEV`, a
  `select()` returns, and the path disappears. If the driver was
  killed, a blocked `read()` fails with `ESRCH`. Open the path again
  once the driver is back.
- `write()` is not supported.

## devctl commands

Each structure starts with its size, so later versions can grow it:
fill in `.size` and pass the structure's size as `nbytes`. The driver
fills in `.size` in what it returns.

| Command | Structure | What it does |
|---|---|---|
| `DCMD_RHT_GET_INFO` | `struct rht_info` | part, driver version, backend, bus, address, the sensor's serial number (0 until it has answered), period and precision, record and ring size |
| `DCMD_RHT_GET_CONFIG` | `struct rht_config` | the current period and precision |
| `DCMD_RHT_SET_CONFIG` | `struct rht_config` | changes the period and the precision; the next record is flagged `RHT_REC_CONFIG`, and a new period counts from the change |
| `DCMD_RHT_HEATER` | `struct rht_heater` | runs one heater pulse (below) and returns its record |
| `DCMD_RHT_GET_STATS` | `struct rht_stats` | the driver's state and counters, and the records read and lost on this descriptor |
| `DCMD_RHT_FLUSH` | none | moves this descriptor to the newest record |

Errors:

- `EPERM`: `SET_CONFIG` or `HEATER` on a descriptor not opened for
  writing.
- `EINVAL`: `nbytes` smaller than the structure, a `.size` this version
  does not know, a period or precision out of range, a heater power
  or time the sensor does not have, or a heater `reserved` field that
  is not 0. Nothing changes.
- `EBUSY`: another `SET_CONFIG` or `HEATER` is running.
- `EINTR` or `EBADF`: a signal or timeout ended a waiting `SET_CONFIG`
  or `HEATER`, or another thread closed the descriptor. The command
  still runs to its end; only its answer is lost.
- `EAGAIN`: a heater pulse while the sensor is not running, or one that
  would break the heater's duty limit.
- `ERANGE`: a heater pulse while the sensor is above 65 °C, or before
  it has measured at all.
- `ENOTTY`: not a command of this driver.
- Another error from `SET_CONFIG` with a new period: the driver could
  not start the timer for it, and logs why. Nothing changes; the old
  period and precision stay.

```c
#include <devctl.h>
#include <fcntl.h>
#include <rht.h>

struct rht_config cfg = { .size = sizeof(cfg) };
int fd = open("/dev/rht0", O_RDWR);

devctl(fd, DCMD_RHT_GET_CONFIG, &cfg, sizeof(cfg), NULL);
cfg.period_ms = 5000;
devctl(fd, DCMD_RHT_SET_CONFIG, &cfg, sizeof(cfg), NULL);
```

### Counters

`DCMD_RHT_GET_STATS` (`rht-cat -s`) returns:

| Counter | Meaning |
|---|---|
| `state` | `RHT_STATE_INIT`, `_RUN` or `_RECOVERY` (see [States](#states)) |
| `records` | records made since the driver started |
| `i2c_errors` | transfers to the sensor that failed and were not made good by a retry: a command the sensor did not acknowledge, an answer it did not send. While the sensor is gone, each attempt to bring it up counts its failed transfers, so this grows every second in `RECOVERY` |
| `crc_errors` | answers with a bad checksum (SHT4x datasheet, section 4.4); the driver measures once more at once |
| `read_retries` | reads tried again because the answer to a heater pulse was not ready yet |
| `skipped` | measurement periods that fell due while a heater pulse ran; they are dropped, not made late |
| `recoveries` | times the driver went to `RECOVERY`: the sensor stopped answering, or did not answer at start-up |
| `sensor_changes` | times the driver brought the sensor up again and found another serial number |
| `heater_pulses`, `heater_ms` | heater pulses the sensor took, and their heater time |
| `fd_records`, `fd_lost` | records read on this descriptor, and records it missed by reading too slowly |

## The heater

The SHT4x has a heater that can dry the sensor, for example after
condensation (SHT4x datasheet, section 4.9). It runs at 20, 110 or
200 mW for 100 or 1000 ms and switches itself off; at the end the
sensor measures, still warm.

```c
struct rht_heater h = {
	.size = sizeof(h),
	.power_mw = RHT_HEATER_20MW,
	.time_ms = RHT_HEATER_SHORT_MS,
};
int error = devctl(fd, DCMD_RHT_HEATER, &h, sizeof(h), NULL);
/* h.rec is the measurement at the end of the pulse. */
```

The client waits until the pulse is over. The record also goes to every
reader, flagged `RHT_REC_HEATED`, and so do the periodic records of the
next 10 s after a 100 ms pulse, or of the next 30 s after a 1000 ms
pulse. On an SHT40 the temperature reading falls back within seconds,
but the humidity reading goes below the air's after the pulse and
stays there for about 10 s, even after a 100 ms pulse. Periods that
fall due during the pulse are skipped and counted. The sensor is busy
for the whole pulse, so nothing else is sent to it meanwhile.

A guard protects the sensor. It refuses a pulse, before anything is
sent:

- with `EAGAIN` when the heater would be on for more than 10 % of the
  time, the datasheet's limit. After a pulse ends, the next one must
  wait 9 times the longer of its own longest time (SHT4x datasheet,
  Table 9) and the time the previous pulse took: about 1.1 s between
  two 100 ms pulses, about 10 s when either is a 1 s pulse.
- with `ERANGE` when the latest good temperature reading is above
  65 °C, the datasheet's limit, or when there is none yet. The latest
  reading may be the heater pulse's own record, which is warmer than
  the air: after a strong pulse a second one can get `ERANGE` until a
  periodic record shows the sensor has cooled down.

The guard remembers the pulses of the running driver only. After a
restart it knows no earlier pulse, so wait the time above yourself
before the first pulse.

## rht-cat

`rht-cat` prints records one per line: the time in seconds, the
sequence number, the flags (or `-`), the temperature in degrees Celsius
and the relative humidity in percent. Humidity outside 0 to 100 % is
shown clamped and marked with `*`.

```
rht-cat [-d path] [-n count] [-w] [-f]
rht-cat [-d path] -i | -s | -C ms,prec | -H mW,ms
```

| Option | What it does |
|---|---|
| `-d path` | device, default `/dev/rht0` |
| `-n count` | stop after count records |
| `-w` | non-blocking reads, waiting in `select()` between them |
| `-f` | `DCMD_RHT_FLUSH` before reading |
| `-i` | `DCMD_RHT_GET_INFO` |
| `-s` | `DCMD_RHT_GET_STATS` |
| `-C ms,prec` | `DCMD_RHT_SET_CONFIG` with this period and precision, such as `-C 5000,low` |
| `-H mW,ms` | `DCMD_RHT_HEATER`, such as `-H 20,100`; prints the pulse's record |

`-C` and `-H` open the device for writing. Without write permission
they ask on a read-only descriptor, so the driver's own `EPERM` shows.
At the end, or on SIGINT or SIGTERM, `rht-cat` prints a summary to
standard error: records, gaps in the sequence numbers, and records
flagged `LOST`. Exit status 0 on success, 1 on an error, 2 for a bad
option.

```
13526.104912685          7 -                +28.084 C  +75.735 %RH
13604.638335444        147 HEATED           +31.019 C  +76.231 %RH
```

## The simulated sensor

`-b sim` runs the driver on a simulated SHT4x inside the driver instead
of the I2C bus: the same code brings it up, measures, heats and serves
the records. It is a test mode, for trying applications and the driver
on a Pi with nothing wired. `-d` and `-a` are ignored. The simulated
sensor follows the datasheet; where the datasheet leaves details open
it makes its own choices, listed at the top of
[sim/sht4x_sim.h](../sim/sht4x_sim.h). Its heater model was fitted to
heater pulses on one SHT40: the temperature reading rises and falls
back over seconds, and the humidity reading goes up during the pulse,
then below the air's for seconds.

It starts in air of 25 °C and 50 %RH. A script (`-s`) or the control
file (`-c`) changes the air and injects faults. One command per line,
`<delay ms> <command>`, where the delay counts from the line before
(in the control file, from when the driver read it); `#` starts a
comment:

| Command | Effect |
|---|---|
| `env mc mpct` | the air: temperature in milli-degrees Celsius, humidity in milli-percent |
| `mute ms` | the sensor is unplugged for ms, then powers up again |
| `nack n` | the next n transfers are not acknowledged |
| `crc n` | the next n answers have a bad checksum |
| `power` | the sensor loses power and starts again |
| `busy ms` | the sensor stays busy for ms |
| `swap serial` | another sensor with this serial number is plugged in |
| `loop` | start again from the first line (script only) |

[config/sim.script.example](../config/sim.script.example) is a short
scenario. The driver reads the control file once a second, runs its
lines and deletes it, so the next lines can be written to it:

```sh
rht-sht4x -b sim -c /tmp/rht-ctl -U <uid>:<gid> &
echo "0 env 30000 80000" > /tmp/rht-ctl
```

## States

| State | Meaning |
|---|---|
| `INIT` | starting, or stopped |
| `RUN` | measuring on each period |
| `RECOVERY` | the sensor does not answer; the driver tries to bring it up again every second |

Three failed measurements in a row take the driver from `RUN` to
`RECOVERY`; a heater pulse that reached the sensor counts like a
measurement. Each change of state is one line in the log, with the
reason; failed measurements are logged too, at most five lines a
second:

```
rht-sht4x: RECOVERY: 3 measurements in a row failed at 0x44 on /dev/i2c1: Input/output error at the write (I2C status 0x10)
rht-sht4x: RUN: sensor running at 0x44 on /dev/i2c1, serial 0x0a06087a
```

Readers stay open meanwhile: their reads block while there are no
records, and the first record afterwards is flagged `RHT_REC_RESTART`.
If the serial number has changed, the log says so and
`sensor_changes` counts it.
[architecture.md](architecture.md#states-and-recovery) lists each
fault the driver handles and what it does.

## Running with a security policy

A QNX security policy gives a process a type, and its rules say what a
process of that type may do.
[config/secpol.txt.example](../config/secpol.txt.example) has the rules
for this driver, with the type `rht_t` and a comment for each right. Put
them in your own policy and compile that with `secpolcompile`. With a policy in force, start the driver
with its type and as the user it runs as. It then never runs as root and
needs no `-U`:

```sh
on -T <type> -u <uid>:<gid>,<i2c gid> rht-sht4x &
```

- The type needs an `allow_attach` rule for `/dev/rht0` and the
  abilities for start-up, among them `channel_connect` for the type of
  the I2C driver.
- Once the path is attached and the I2C bus is open, the driver changes
  to the type that the policy derives from its own with the name `run`.
  It logs `security policy: changed type after start-up`. The
  connections it needs are open by then, so this second type needs no
  abilities to read the sensor, serve clients and stop.
- If the policy derives no such type, the driver goes on with the type
  it was started with.
- The type of a client needs the `channel_connect` ability for the type
  the driver was started with.
- Starting as root with `-U` works with a policy too. The driver changes
  type first and then drops root, so the second type needs the `setuid`
  and `setgid` abilities for the `-U` IDs.

A `mount_point` rule for `/dev/rht0` sets the owner, the permissions and
an access control list of the path, in place of `-m`. The driver reads
the rule from `/proc/boot/secpol.bin` when it starts, and the policy
need not be pushed for it. Without the rule, `/dev/rht0` belongs to the
user the driver was started as, and that user can then change the period
and the precision and run a heater pulse.

Under `plms`, give the task the type and the user, and leave `-U` out of
its `args`: `stype = "rht_t"`, `user = "<uid>:<gid>"` and
`groups = [<i2c gid>]`. Without a policy `plms` ignores
`stype`, and the driver then has to start as root, with `-U`.

Without a security policy the driver starts and runs as described in
[Starting the driver](#starting-the-driver).

## Running under plms

QNX's platform lifecycle manager, `plms`, can start the driver once the
I2C resource manager is up, and start it again if it ends. A component
for it, also in [config/plms.conf.example](../config/plms.conf.example):

```
component "rht" {
    task "main" {
        command = "<dir>/rht-sht4x"
        args = "-U <uid>:<gid>,<i2c gid>"
        waitfor_pathname("/dev/i2c1", 100, 10000)
        exec()
    }
    task "recovery" {
        repair = "RESTART"
        max_tries = 5
        wait_time = 500
    }
    start_sequence = ["main"]
}
```

- Check the file with `plms -d <file>`, then start the component as
  root with `plms -s rht <file>`.
- plms starts the driver as root, and the driver drops to the `-U` user
  once `/dev/rht0` is attached, as it does when started by hand. When
  plms starts it again, it starts as root and drops again.
- With `repair = "RESTART"`, plms starts the driver again when it ends,
  up to `max_tries` times.
  The plms documentation describes `max_tries` and `wait_time`.
- Stopping plms does not stop the driver it started; stop that one too,
  by its pid.
- `plms` and its library `libplms.so.1` are part of the QNX SDP; copy
  them to the target if its image does not have them.

## What clients see when the driver restarts

| What happened | A blocked `read()` | `open("/dev/rht0")` |
|---|---|---|
| The driver was stopped (SIGTERM, SIGINT, SIGHUP) | fails with `ENODEV` | fails with `ENOENT` until the driver is started again |
| The driver was killed or crashed | fails with `ESRCH` | fails with `ENOENT` until plms (or someone) starts it again |
| The driver is back | | works; the new descriptor starts at the newest record |

A client that should survive a restart closes its descriptor after such
an error and opens the path again, retrying while `open()` fails with
`ENOENT`. Sequence numbers start again with the new driver, and its
first record carries no `RHT_REC_RESTART`: for the new driver it is
the first bring-up.

## Known limitations

The [README](../README.md#known-limitations) lists them. Two that
clients meet: a client waiting in `select()` or `poll()` is woken when
the driver stops, but not when it is killed or crashes, so it learns of
it on its next call on the descriptor; and the heater guard remembers
the pulses of the running driver only ([The heater](#the-heater)).
