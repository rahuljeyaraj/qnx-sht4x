# SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
# SPDX-License-Identifier: Apache-2.0
#
# Host unit tests for the portable driver code and the simulated SHT4x.
# Needs a C99 compiler and GNU make, no QNX SDP.
#
#   make check
#   make check CC=gcc CFLAGS="-Wall -Wextra -Werror -fsanitize=address,undefined -g"

CC	?= cc
CFLAGS	?= -Wall -Wextra -Werror -g
# Kept out of CFLAGS so a CFLAGS given on the command line cannot drop it.
STD	= -std=c99 -pedantic
CPPFLAGS += -I../include -I../src -I../sensirion -I../sim

BUILD	= ../build/host
TESTS	= test_units test_hal test_sim test_script test_core test_ring \
    test_state test_opts test_simdev test_chip
BINS	= $(TESTS:%=$(BUILD)/%)

# Sources each test program links besides its own file and the harness.
SRCS_test_units = ../src/rht_units.c
SRCS_test_hal = ../src/rht_hal.c ../src/rht_units.c
SRCS_test_core = ../src/rht_core.c ../src/rht_hal.c ../src/rht_units.c \
    ../src/rht_state.c
SRCS_test_ring = ../src/rht_ring.c
SRCS_test_state = ../src/rht_state.c
SRCS_test_opts = ../src/rht_opts.c
SRCS_test_simdev = ../src/rht_simdev.c ../src/rht_core.c ../src/rht_hal.c \
    ../src/rht_units.c
SRCS_test_chip = ../src/rht_chip.c ../src/rht_simdev.c ../src/rht_core.c \
    ../src/rht_hal.c ../src/rht_units.c ../src/rht_state.c \
    ../src/rht_ring.c ../src/rht_opts.c
# Prebuilt objects each test program links: Sensirion's driver, the
# simulated SHT4x and its script player.
OBJS_test_hal = $(SN_OBJS)
OBJS_test_sim = $(BUILD)/sim/sht4x_sim.o
OBJS_test_script = $(BUILD)/sim/sht4x_script.o $(BUILD)/sim/sht4x_sim.o
OBJS_test_core = $(SN_OBJS) $(BUILD)/sim/sht4x_sim.o
OBJS_test_simdev = $(SN_OBJS) $(BUILD)/sim/sht4x_sim.o \
    $(BUILD)/sim/sht4x_script.o
OBJS_test_chip = $(OBJS_test_simdev)

# Sensirion's driver, imported unchanged, built once with the same flags
# as the tests.
SN_SRCS	= ../sensirion/sht4x_i2c.c ../sensirion/sensirion_common.c \
    ../sensirion/sensirion_i2c.c
SN_OBJS	= $(SN_SRCS:../sensirion/%.c=$(BUILD)/sensirion/%.o)
SN_HDRS	= $(wildcard ../sensirion/*.h)

# The simulated SHT4x, built with its own directory as the only include
# path, so that it cannot use a driver or Sensirion header.
SIM_HDRS = $(wildcard ../sim/*.h)

HARNESS	= t.c t.h
HDRS	= $(wildcard ../include/*.h ../src/*.h) $(SN_HDRS) $(SIM_HDRS)

.PHONY: all check clean FORCE
.DELETE_ON_ERROR:

all: $(BINS)

check: $(BINS)
	@fail=0; \
	for t in $(BINS); do \
		echo "# $${t##*/}"; \
		$$t || fail=1; \
	done; \
	exit $$fail

# Rebuild everything when the compiler or the flags change, so a run with
# sanitizers never reuses binaries built without them.
$(BUILD)/flags: FORCE | $(BUILD)
	@echo '$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS)' | \
	    cmp -s - $@ || \
	    echo '$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS)' > $@

.SECONDEXPANSION:
$(BINS): $(BUILD)/%: %.c $$(SRCS_$$*) $$(OBJS_$$*) $(HARNESS) $(HDRS) \
    $(BUILD)/flags | $(BUILD)
	$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) -o $@ $< t.c $(SRCS_$*) $(OBJS_$*) \
	    $(LDFLAGS)

$(SN_OBJS): $(BUILD)/sensirion/%.o: ../sensirion/%.c $(SN_HDRS) \
    $(BUILD)/flags | $(BUILD)/sensirion
	$(CC) $(STD) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(BUILD)/sim/%.o: ../sim/%.c $(SIM_HDRS) $(BUILD)/flags | $(BUILD)/sim
	$(CC) $(STD) -I../sim $(CFLAGS) -c -o $@ $<

$(BUILD) $(BUILD)/sensirion $(BUILD)/sim:
	mkdir -p $@

clean:
	rm -rf $(BUILD)
