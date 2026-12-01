/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include "rht.h"
#include "rht_ring.h"

int
rht_ring_init(struct rht_ring *r, struct rht_record *buf, uint32_t size)
{
	if (size == 0 || (size & (size - 1)) != 0)
		return (EINVAL);
	r->rec = buf;
	r->size = size;
	r->head_seq = 0;
	return (0);
}

void
rht_ring_append(struct rht_ring *r, const struct rht_record *in, size_t n)
{
	struct rht_record *dst;
	size_t i;

	for (i = 0; i < n; i++) {
		dst = &r->rec[r->head_seq & (r->size - 1)];
		*dst = in[i];
		dst->seq = r->head_seq++;
	}
}

void
rht_ring_reader_init(const struct rht_ring *r, struct rht_ring_reader *rd)
{
	rd->next_seq = r->head_seq;
	rd->lost = 0;
}

/* Unsigned differences stay right when seq wraps at 2^32. */
static uint32_t
behind(const struct rht_ring *r, const struct rht_ring_reader *rd)
{
	return (r->head_seq - rd->next_seq);
}

size_t
rht_ring_read(const struct rht_ring *r, struct rht_ring_reader *rd,
    struct rht_record *out, size_t max, uint32_t *lost)
{
	uint32_t avail, missed;
	size_t i, n;

	/* Nothing moves when nothing can be copied, so LOST is not missed. */
	*lost = 0;
	if (max == 0)
		return (0);
	avail = behind(r, rd);
	missed = 0;
	if (avail > r->size) {
		missed = avail - r->size;
		rd->next_seq += missed;
		rd->lost += missed;
		avail = r->size;
	}
	*lost = missed;
	n = avail < max ? avail : max;
	for (i = 0; i < n; i++)
		out[i] = r->rec[(rd->next_seq + (uint32_t)i) & (r->size - 1)];
	if (n > 0 && missed != 0)
		out[0].flags |= RHT_REC_LOST;
	rd->next_seq += (uint32_t)n;
	return (n);
}

void
rht_ring_flush(const struct rht_ring *r, struct rht_ring_reader *rd)
{
	rd->next_seq = r->head_seq;
}

uint32_t
rht_ring_unread(const struct rht_ring *r, const struct rht_ring_reader *rd)
{
	uint32_t avail;

	avail = behind(r, rd);
	return (avail < r->size ? avail : r->size);
}
