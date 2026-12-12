/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The resource manager behind /dev/rht0. One thread runs it: the main
 * thread, after start-up. It owns the clients: their file descriptors
 * (each with its own position in the record ring), blocked read() calls,
 * select() and ionotify() requests, and devctl() replies. It never
 * touches the sensor.
 *
 * The thread that talks to the sensor shares four things with it, all
 * under one lock: the record ring it appends to, the info and counters it
 * publishes, and the command slot through which a client's SET_CONFIG or
 * HEATER reaches it. That thread tells the resource manager thread about
 * new records and finished commands with pulses on its channel, and is
 * told about a new command through a hook.
 */

#ifndef RHT_RESMGR_H
#define RHT_RESMGR_H

/*
 * <sys/iofunc.h> comes first: it makes the handler types of
 * <sys/dispatch.h> take the iofunc OCB instead of void.
 */
/* clang-format off */
#include <sys/iofunc.h>
#include <sys/dispatch.h>
/* clang-format on */

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rht.h"
#include "rht_ring.h"

/* Records one read() returns at most; fewer than asked is allowed. */
#define RHT_RM_READ_MAX 256

struct rht_rm_waiter;

/* Commands that need the thread that talks to the sensor. */
enum rht_rm_cmd_kind {
	RHT_RM_CMD_SET_CONFIG,
	RHT_RM_CMD_HEATER,
};

enum rht_rm_cmd_state {
	RHT_RM_CMD_IDLE,    /* the slot is free */
	RHT_RM_CMD_PENDING, /* filled in, not taken yet */
	RHT_RM_CMD_RUNNING, /* being run */
	RHT_RM_CMD_DONE,    /* the result waits for the reply */
};

/* The one command at a time that is run for a client. */
struct rht_rm_cmd {
	enum rht_rm_cmd_kind kind;
	enum rht_rm_cmd_state state;
	rcvid_t rcvid;	   /* the client waiting for the reply; 64 bits */
	const void *owner; /* its open file descriptor (OCB) */
	/*
	 * Set when the client was answered already (unblocked: EINTR; its
	 * descriptor closed: EBADF) or is gone: the result is dropped, with
	 * no reply.
	 */
	bool orphaned;
	int error; /* the result: 0 or an errno */
	union {
		struct rht_config cfg;	  /* SET_CONFIG input */
		struct rht_heater heater; /* HEATER input, then its result */
	} u;
};

struct rht_rm_hooks {
	void *arg;
	/*
	 * Tells the thread that talks to the sensor that a command is
	 * waiting in the slot. Called by the resource manager thread; must
	 * not block. Returns 0 or an errno.
	 */
	int (*cmd)(void *arg);
};

struct rht_rm {
	iofunc_attr_t attr; /* first: the handlers find the rest from it */
	iofunc_mount_t mount;
	iofunc_funcs_t ocb_funcs;
	iofunc_notify_t notify[3]; /* select() and ionotify() requests */
	dispatch_t *dpp;
	dispatch_context_t *ctp;
	resmgr_connect_funcs_t connect_funcs;
	resmgr_io_funcs_t io_funcs;
	int id;	       /* secpol_resmgr_attach() link, or -1 */
	int stop_code; /* pulse codes on our channel, or -1 */
	int data_code;
	int done_code;
	int coid;	/* connection to our own channel, or -1 */
	bool stopping;	/* set by the stop pulse */
	int stop_signo; /* the signal that stopped us, or 0 */
	struct rht_rm_waiter *waiters; /* blocked read() calls, oldest first */
	struct rht_rm_hooks hooks;

	/* Shared with the thread that talks to the sensor; lock held. */
	pthread_mutex_t lock;
	bool lock_made;
	struct rht_ring ring;
	struct rht_record *ring_buf;
	bool data_pending; /* a data pulse is on its way */
	struct rht_info info;
	struct rht_stats stats;
	struct rht_rm_cmd cmd;

	/* Resource manager thread only: what replies are copied from. */
	struct rht_record out[RHT_RM_READ_MAX];
	union {
		struct rht_info info;
		struct rht_config cfg;
		struct rht_stats stats;
	} reply;
};

/*
 * Creates the dispatch structure, the record ring of ring_size records
 * (a power of two) and attaches path with the given permission bits,
 * unless a security policy sets others. Called at start-up, as root or
 * with a type that the security policy allows to attach path. info is what
 * DCMD_RHT_GET_INFO returns until the thread that talks to the sensor
 * publishes its own. Returns 0 or an errno; on failure nothing is left
 * attached.
 */
int rht_rm_attach(struct rht_rm *rm, const char *path, mode_t mode,
    uint32_t ring_size, const struct rht_info *info,
    const struct rht_rm_hooks *hooks);

/*
 * Asks the dispatch loop to stop: sends the stop pulse with the signal
 * number (0 when the driver stops for another reason). Any thread.
 * Returns 0 or an errno.
 */
int rht_rm_stop(struct rht_rm *rm, int signo);

/*
 * Runs the dispatch loop until the stop pulse arrives. Blocked readers
 * and a client waiting for a command then get ENODEV. Returns 0 or an
 * errno.
 */
int rht_rm_run(struct rht_rm *rm);

/* Detaches the path and frees what rht_rm_attach() made. */
void rht_rm_detach(struct rht_rm *rm);

/*
 * Appends n records to the ring, sets each one's seq to the number the
 * ring gave it, and wakes the readers. Thread that talks to the sensor;
 * takes the lock, and must not be called with it held.
 */
void rht_rm_records(struct rht_rm *rm, struct rht_record *r, size_t n);

/*
 * Publishes the counters (records and the per-descriptor fields are
 * ignored) and the info. Thread that talks to the sensor; takes the
 * lock. DCMD_RHT_GET_INFO and DCMD_RHT_GET_STATS return copies of what
 * was published last, so a client never sees counters that the thread
 * is changing.
 */
void rht_rm_publish(struct rht_rm *rm, const struct rht_info *info,
    const struct rht_stats *stats);

/*
 * Takes the waiting command, if there is one, into cmd and marks it
 * running. A command whose client gave up before it ran is dropped here.
 * Returns true if cmd holds a command to run. Thread that talks to the
 * sensor.
 */
bool rht_rm_cmd_take(struct rht_rm *rm, struct rht_rm_cmd *cmd);

/*
 * Stores the result of the command taken with rht_rm_cmd_take() (error,
 * and the result structure) and tells the resource manager thread to
 * reply. Thread that talks to the sensor.
 */
void rht_rm_cmd_done(struct rht_rm *rm, const struct rht_rm_cmd *cmd);

#endif /* RHT_RESMGR_H */
