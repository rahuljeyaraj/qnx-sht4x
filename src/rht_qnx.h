/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * QNX platform layer: the I2C bus through the QNX I2C framework, and
 * the events the thread that talks to the sensor waits for (the
 * measurement period, the 1 s tick, the simulated sensor's timer, and
 * the requests other threads send it).
 *
 * This header uses no QNX types. Only rht_qnx.c includes the QNX headers
 * it needs. The layer logs nothing: functions return an errno value and,
 * where it helps, what the I2C driver reported, for the caller to log.
 *
 * Every function that returns int returns 0 or a positive errno value.
 */

#ifndef RHT_QNX_H
#define RHT_QNX_H

#include <stdint.h>

#include "rht_bus.h"

struct rht_qnx;

/*
 * The most bytes one transfer moves. The longest SHT4x transfer is an
 * answer of 6 bytes (SHT4x datasheet, section 4.3); longer transfers
 * fail with EMSGSIZE before anything is sent.
 */
#define RHT_QNX_XFER_MAX 32

/* What rht_qnx_wait() returns in *ev. */
enum rht_qnx_event {
	RHT_QNX_EV_PERIOD,  /* the measurement period timer */
	RHT_QNX_EV_TICK,    /* the 1 s tick timer */
	RHT_QNX_EV_CMD,	    /* sent: a client command is waiting */
	RHT_QNX_EV_STOP,    /* sent: the driver is stopping */
	RHT_QNX_EV_SIMTICK, /* the simulated sensor's timer */
};

/* What the I2C driver reports about itself (DCMD_I2C_DRIVER_INFO). */
struct rht_qnx_i2c_info {
	uint32_t speed_mode; /* I2C_SPEED_* bits from <hw/i2c.h> */
	uint32_t addr_mode;  /* I2C_ADDRFMT_* bits */
	uint32_t verbosity;
	uint32_t caps; /* I2C_CAPS_* bits */
};

/*
 * The bus operations for the sensor code, on a struct rht_qnx after
 * rht_qnx_i2c_open(). A write is one DCMD_I2C_SEND and a read one
 * DCMD_I2C_RECV, each ending with a stop: the SHT4x answers in a
 * separate read, not after a repeated start (SHT4x datasheet, section
 * 4.1). A transfer to any address but the one given to
 * rht_qnx_i2c_open() is refused with EINVAL before the bus. A failed
 * transfer returns the I2C driver's errno (EIO when the device does not
 * acknowledge) and keeps the driver's status bits for
 * rht_qnx_i2c_status(). now_ns reads CLOCK_MONOTONIC, which a change of
 * the time of day does not move. Thread that talks to the sensor only.
 */
extern const struct rht_bus_ops rht_qnx_bus_ops;

/*
 * Waits until path exists, checking every 100 ms, for at most timeout_ms
 * milliseconds. Returns ETIMEDOUT if it does not appear: at boot the
 * driver can start before the I2C driver. Start-up.
 */
int rht_qnx_wait_path(const char *path, uint32_t timeout_ms);

/*
 * Allocates the platform state and creates the private channel the
 * events arrive on. Touches no hardware. Start-up, before the thread
 * that talks to the sensor exists.
 */
int rht_qnx_create(struct rht_qnx **qp);

/*
 * Deletes the timers, closes the I2C device and the channel, and frees
 * q. Shutdown, after the thread that talks to the sensor has stopped.
 * q may be NULL.
 */
void rht_qnx_destroy(struct rht_qnx *q);

/*
 * Opens the I2C master device at path (such as /dev/i2c1) for the
 * device at the 7-bit address addr. The bus speed is left as the I2C
 * driver was started: other devices on the bus share it. Start-up.
 */
int rht_qnx_i2c_open(struct rht_qnx *q, const char *path, uint8_t addr);

/* Reads what the I2C driver reports about itself. */
int rht_qnx_i2c_info(struct rht_qnx *q, struct rht_qnx_i2c_info *info);

/*
 * Returns the I2C status bits (I2C_STATUS_* from <hw/i2c.h>) the driver
 * reported after the last failed transfer, or 0 if none failed or the
 * driver could not say. After a bus error.
 */
uint32_t rht_qnx_i2c_status(const struct rht_qnx *q);

/*
 * Starts the timer that sends RHT_QNX_EV_PERIOD every period_ms
 * milliseconds, the first one period_ms from now. Starting it again
 * changes the period and starts counting anew; a period event of the
 * timer before is dropped, even if it was already waiting. If the new
 * timer cannot be made, the one before keeps running as it was. Thread
 * that talks to the sensor. Returns 0 or an errno.
 */
int rht_qnx_period_start(struct rht_qnx *q, uint32_t period_ms);

/*
 * After rht_qnx_wait() returned RHT_QNX_EV_PERIOD, returns the time, on
 * the CLOCK_MONOTONIC scale of now_ns, at which that event's period
 * fell due. The count of periods adds one per event plus the timer's
 * overrun count, so the time holds whether the expiries arrive as
 * separate events or as overruns; after an overrun it is the time of
 * the latest period. 0 before the first period event.
 */
uint64_t rht_qnx_period_due(const struct rht_qnx *q);

/*
 * After rht_qnx_wait() returned RHT_QNX_EV_PERIOD, returns how many
 * periods that event stands for: 1 plus the timer's overrun count. The
 * earlier ones fell due one period apart before the time
 * rht_qnx_period_due() gives. 0 before the first period event.
 */
uint64_t rht_qnx_period_n(const struct rht_qnx *q);

/*
 * Starts a timer that sends RHT_QNX_EV_TICK every period_ms
 * milliseconds. Called once, at start-up.
 */
int rht_qnx_tick_start(struct rht_qnx *q, uint32_t period_ms);

/*
 * Starts a timer that sends RHT_QNX_EV_SIMTICK every period_ms
 * milliseconds, for the simulated sensor. Called once, at start-up.
 */
int rht_qnx_simtick_start(struct rht_qnx *q, uint32_t period_ms);

/*
 * Blocks until an event arrives and stores it in *ev, or returns
 * ETIMEDOUT after timeout_ms milliseconds (0 waits forever). Only the
 * thread that talks to the sensor calls it.
 */
int rht_qnx_wait(struct rht_qnx *q, uint32_t timeout_ms,
    enum rht_qnx_event *ev);

/*
 * Queues ev for the thread that talks to the sensor as if it had
 * happened: the resource manager thread sends CMD, the signal thread
 * STOP. Any thread; takes no lock and does not block.
 */
int rht_qnx_send(struct rht_qnx *q, enum rht_qnx_event ev);

#endif /* RHT_QNX_H */
