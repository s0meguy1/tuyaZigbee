# Executes the real light/moes_dim.c on the host. That file is deliberately
# free of SDK/ZCL/hardware dependencies so this needs no shim at all.
#
# This one proves the output ARITHMETIC; lamp_hosttest proves the timing of the
# fades by running the whole light code.

.PHONY: check
check: test_level_curve
	./test_level_curve

CC     ?= cc
CFLAGS ?= -std=c99 -Wall -Wextra -Werror -O1 -g

test_level_curve: test_level_curve.c ../../light/moes_dim.c ../../light/moes_dim.h
	$(CC) $(CFLAGS) -o $@ test_level_curve.c ../../light/moes_dim.c

.PHONY: clean
clean:
	rm -f test_level_curve
