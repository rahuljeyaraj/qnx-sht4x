/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Sensirion's six I2C functions, declared in sensirion_i2c_hal.h, on top
 * of the bus seam. See rht_hal.h.
 *
 * Sensirion's driver passes the return value of these functions up
 * unchanged, so they return only Sensirion's own codes: NO_ERROR,
 * I2C_NACK_ERROR or I2C_BUS_ERROR. The errno is kept here.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include "rht_bus.h"
#include "rht_hal.h"
#include "sensirion_common.h"
#include "sensirion_i2c.h"
#include "sensirion_i2c_hal.h"

/*
 * The I2C general call address. A general call reset resets every device
 * on the bus that listens to it, not only the SHT4x (SHT4x datasheet,
 * section 4.8), and other drivers' devices share the bus. Sensirion's
 * sensirion_i2c_general_call_reset() sends one, so transfers to this
 * address are refused here, where every Sensirion transfer passes.
 */
#define I2C_GENERAL_CALL_ADDR 0x00

static struct {
	const struct rht_bus_ops *ops;
	void *arg;
	int err;		/* first errno since rht_hal_take_err() */
	enum rht_hal_step step; /* the transfer that gave err */
} hal;

void
rht_hal_bind(const struct rht_bus_ops *ops, void *arg)
{
	hal.ops = ops;
	hal.arg = arg;
	hal.err = 0;
	hal.step = RHT_HAL_STEP_NONE;
}

void
rht_hal_take_err(int *err, enum rht_hal_step *step)
{
	if (err != NULL)
		*err = hal.err;
	if (step != NULL)
		*step = hal.step;
	hal.err = 0;
	hal.step = RHT_HAL_STEP_NONE;
}

const char *
rht_hal_step_name(enum rht_hal_step step)
{
	switch (step) {
	case RHT_HAL_STEP_WRITE:
		return ("write");
	case RHT_HAL_STEP_READ:
		return ("read");
	case RHT_HAL_STEP_NONE:
		break;
	}
	return ("none");
}

/*
 * Turns the result of a bus operation into Sensirion's code. The first
 * failure since the last rht_hal_take_err() is kept: a later one is
 * usually a result of it.
 */
static int8_t
hal_result(int err, enum rht_hal_step step)
{
	if (err == 0)
		return (NO_ERROR);
	if (hal.err == 0) {
		hal.err = err;
		hal.step = step;
	}
	/* The bus reports a missing acknowledge as EIO (rht_bus.h). */
	return (err == EIO ? I2C_NACK_ERROR : I2C_BUS_ERROR);
}

/*
 * Called by Sensirion's driver, in the thread that talks to the sensor,
 * for each command it sends. A write to the general call address is
 * refused with EINVAL and never reaches the bus.
 */
int8_t
sensirion_i2c_hal_write(uint8_t address, const uint8_t *data, uint8_t count)
{
	if (address == I2C_GENERAL_CALL_ADDR)
		return (hal_result(EINVAL, RHT_HAL_STEP_WRITE));
	if (hal.ops == NULL)
		return (hal_result(ENODEV, RHT_HAL_STEP_WRITE));
	return (hal_result(hal.ops->write(hal.arg, address, data, count),
	    RHT_HAL_STEP_WRITE));
}

/*
 * Called by Sensirion's driver, in the thread that talks to the sensor,
 * for each answer it reads. A read from the general call address is
 * refused with EINVAL, as a write is.
 */
int8_t
sensirion_i2c_hal_read(uint8_t address, uint8_t *data, uint8_t count)
{
	if (address == I2C_GENERAL_CALL_ADDR)
		return (hal_result(EINVAL, RHT_HAL_STEP_READ));
	if (hal.ops == NULL)
		return (hal_result(ENODEV, RHT_HAL_STEP_READ));
	return (hal_result(hal.ops->read(hal.arg, address, data, count),
	    RHT_HAL_STEP_READ));
}

/*
 * Called by Sensirion's driver between a command and its answer, with
 * the wait Sensirion chose for that command.
 */
void
sensirion_i2c_hal_sleep_usec(uint32_t useconds)
{
	if (hal.ops != NULL)
		hal.ops->delay_us(hal.arg, useconds);
}

/* One bus, chosen by the backend: there is nothing to select. */
int16_t
sensirion_i2c_hal_select_bus(uint8_t bus_idx)
{
	(void)bus_idx;
	return (NO_ERROR);
}

/* The backend opens the bus itself: there is nothing to set up. */
void
sensirion_i2c_hal_init(void)
{
}

/* The backend closes the bus itself: there is nothing to release. */
void
sensirion_i2c_hal_free(void)
{
}
