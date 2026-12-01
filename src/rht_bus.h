/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The seam between the portable driver code and the bus. The QNX I2C
 * backend and the simulated sensor each provide one set of these
 * operations; the code above them cannot tell which one it talks to.
 * Portable C99.
 *
 * The SHT4x has no register address and no repeated start: a command is
 * a plain write, and the answer is a separate plain read once the sensor
 * is done (SHT4x datasheet, section 4.1). So the seam has plain writes
 * and reads only.
 */

#ifndef RHT_BUS_H
#define RHT_BUS_H

#include <stddef.h>
#include <stdint.h>

struct rht_bus_ops {
	/*
	 * Writes len bytes to the device at the 7-bit address addr, then
	 * STOP. Returns 0 or an errno: EIO when the device does not
	 * acknowledge.
	 */
	int (*write)(void *arg, uint8_t addr, const uint8_t *buf, size_t len);
	/*
	 * Reads len bytes from the device at addr, then STOP. Returns 0 or
	 * an errno: EIO when the device does not acknowledge its read
	 * header, which the SHT4x does while it is still busy (SHT4x
	 * datasheet, section 4.1).
	 */
	int (*read)(void *arg, uint8_t addr, uint8_t *buf, size_t len);
	/* Sleeps at least us microseconds (virtual time in the simulator). */
	void (*delay_us)(void *arg, uint32_t us);
	/* Monotonic time in ns (virtual time in the simulator). */
	uint64_t (*now_ns)(void *arg);
};

#endif /* RHT_BUS_H */
