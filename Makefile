# SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
# SPDX-License-Identifier: Apache-2.0
#
# Builds the resource manager rht-sht4x for QNX SDP 8.0 (aarch64le)
# with qcc, the bring-up tool rht-check and the client rht-cat, and runs
# the host unit tests.
# See docs/build.md.
#
#   make          build build/aarch64le/rht-sht4x, rht-check and rht-cat
#                 (needs the SDP environment: source <sdp>/qnxsdp-env.sh)
#   make check    build and run the host tests (gcc, no SDP needed)
#   make clean    remove build/
#   make help     list the targets

NAME	= rht-sht4x
OUT	= build/aarch64le
TARGET	= $(OUT)/$(NAME)
TOOL	= $(OUT)/rht-check
CAT	= $(OUT)/rht-cat

QCC	= qcc -Vgcc_ntoaarch64le
# Copies the #ifdef __USAGE text of a source file into the binary, for
# "use rht-sht4x".
USEMSG	= usemsg

# Each source file is built with one of two flag sets:
#   QNX   start-up, resource manager, QNX platform layer; QNX OS
#         headers
#   PORT  portable C99; only standard C headers, also built by the host
#         tests. Sensirion's driver in sensirion/ is portable too.
# The simulated SHT4x in sim/ is portable as well. Its only include
# directory is sim/, so that it cannot use a driver or Sensirion header;
# the driver includes its headers for the simulated backend (-b sim).
QNX_SRCS = src/rht_main.c src/rht_resmgr.c src/rht_qnx.c
PORT_SRCS = src/rht_units.c src/rht_hal.c src/rht_core.c src/rht_ring.c \
    src/rht_state.c src/rht_opts.c src/rht_simdev.c src/rht_chip.c
SN_SRCS	= sensirion/sht4x_i2c.c sensirion/sensirion_common.c \
    sensirion/sensirion_i2c.c
SIM_SRCS = sim/sht4x_sim.c sim/sht4x_script.c

QNX_CFLAGS = -std=gnu11 -Wall -Wextra -Werror
PORT_CFLAGS = -std=c99 -Wall -Wextra -Werror

COMMON_CFLAGS = -O2 -g -Iinclude -Isensirion -Isim $(DEPFLAGS)
# Header dependencies. qcc ignores a bare -MMD, so pass it to the
# preprocessor directly, which also needs the object name (-MT).
DEPFLAGS = -Wp,-MMD,$(@:.o=.d),-MP,-MT,$@
LDLIBS	= -lslog2 -lsecpol

QNX_OBJS = $(QNX_SRCS:src/%.c=$(OUT)/%.o)
PORT_OBJS = $(PORT_SRCS:src/%.c=$(OUT)/%.o)
SN_OBJS	= $(SN_SRCS:sensirion/%.c=$(OUT)/%.o)
SIM_OBJS = $(SIM_SRCS:sim/%.c=$(OUT)/%.o)
OBJS	= $(QNX_OBJS) $(PORT_OBJS) $(SN_OBJS) $(SIM_OBJS)
# The tool reaches the sensor through the driver's own code: the
# platform layer, Sensirion's driver and the sequences with the heater
# guard.
TOOL_OBJS = $(OUT)/rht-check.o $(OUT)/rht_qnx.o $(OUT)/rht_core.o \
    $(OUT)/rht_hal.o $(OUT)/rht_units.o $(SN_OBJS)

.DEFAULT_GOAL = all
.PHONY: all check clean help
# qcc can leave a partial object behind when the compiler fails.
.DELETE_ON_ERROR:

# Goals that run qcc. check, clean and help work without the SDP.
QCC_GOALS = $(filter-out check clean help,$(or $(MAKECMDGOALS),all))

ifneq ($(QCC_GOALS),)
ifeq ($(QNX_TARGET),)
$(error QNX_TARGET is not set. Run "source <sdp>/qnxsdp-env.sh" first; see docs/build.md)
endif
endif

all: $(TARGET) $(TOOL) $(CAT)

$(TARGET): $(OBJS)
	$(QCC) -o $@ $(OBJS) $(LDLIBS)
	$(USEMSG) $@ src/rht_main.c

$(TOOL): $(TOOL_OBJS)
	$(QCC) -o $@ $(TOOL_OBJS)

# The client includes only the public header: it needs nothing of the
# driver.
$(CAT): tools/rht-cat.c include/rht.h | $(OUT)
	$(QCC) -O2 -g -Iinclude $(QNX_CFLAGS) -o $@ tools/rht-cat.c
	$(USEMSG) $@ tools/rht-cat.c

$(QNX_OBJS): $(OUT)/%.o: src/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(QNX_CFLAGS) -c -o $@ $<

$(OUT)/rht-check.o: tools/rht-check.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(QNX_CFLAGS) -Isrc -c -o $@ $<

$(PORT_OBJS): $(OUT)/%.o: src/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(PORT_CFLAGS) -c -o $@ $<

$(SN_OBJS): $(OUT)/%.o: sensirion/%.c | $(OUT)
	$(QCC) $(COMMON_CFLAGS) $(PORT_CFLAGS) -c -o $@ $<

$(SIM_OBJS): $(OUT)/%.o: sim/%.c | $(OUT)
	$(QCC) -O2 -g -Isim $(DEPFLAGS) $(PORT_CFLAGS) -c -o $@ $<

$(OUT):
	mkdir -p $@

check:
	$(MAKE) -C tests check

clean:
	rm -rf build

help:
	@echo "Targets:"
	@echo "  all    build $(TARGET), $(TOOL) and $(CAT)"
	@echo "         (default; needs the QNX SDP)"
	@echo "  check  build and run the host tests (needs gcc)"
	@echo "  clean  remove build/"

# Header dependencies from the last qcc build. Read only for qcc goals: on
# Windows they hold drive-letter paths that other hosts' make rejects.
ifneq ($(QCC_GOALS),)
-include $(OBJS:.o=.d) $(OUT)/rht-check.d
endif
