/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Sensirion's I2C functions (sensirion/sensirion_i2c_hal.h) on top of
 * the bus seam. Sensirion's driver calls them without a handle, so the
 * seam is bound once, in a file-scope variable: one sensor per process.
 *
 * Sensirion's functions return their own small error codes, which say
 * only "NACK" or "bus error". The errno behind the first failure and
 * the transfer that failed are kept here instead: after a Sensirion call
 * fails, call rht_hal_take_err() to get them.
 *
 * Only the thread that talks to the sensor calls these functions. They
 * take no lock. Portable C99.
 */

#ifndef RHT_HAL_H
#define RHT_HAL_H

#include "rht_bus.h"

/* The transfer that failed first. */
enum rht_hal_step {
	RHT_HAL_STEP_NONE = 0, /* nothing failed */
	RHT_HAL_STEP_WRITE,    /* sensirion_i2c_hal_write() */
	RHT_HAL_STEP_READ,     /* sensirion_i2c_hal_read() */
};

/*
 * Binds Sensirion's I2C functions to ops and arg, and forgets any stored
 * error. ops may be NULL to unbind: the transfers then fail with ENODEV.
 * Transfers to the I2C general call address 0x00 always fail with
 * EINVAL and never reach ops, so no general call reset is ever sent.
 * Called at start-up, before the first Sensirion call.
 */
void rht_hal_bind(const struct rht_bus_ops *ops, void *arg);

/*
 * Stores in *err the errno of the first transfer that failed since the
 * last call, and in *step which transfer it was; 0 and RHT_HAL_STEP_NONE
 * if none failed. Either pointer may be NULL. Clears the stored error.
 * Called by the thread that talks to the sensor, after a Sensirion call
 * failed.
 */
void rht_hal_take_err(int *err, enum rht_hal_step *step);

/*
 * Returns "write", "read" or "none", for log lines. Pure; any thread,
 * usually the one that called rht_hal_take_err().
 */
const char *rht_hal_step_name(enum rht_hal_step step);

#endif /* RHT_HAL_H */
