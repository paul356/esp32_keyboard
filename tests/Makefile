CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O2
INCLUDES = -I../components/ble/include -I../components/control/include
BLE_POLICY_SRC = ../components/ble/ble_recovery_policy.c
BOOT_GATE_POLICY_SRC = ../components/control/boot_gate_policy.c
TEST_BINS = test_ble_recovery_policy test_boot_gate_policy

.PHONY: all test check clean

all: $(TEST_BINS)

test_ble_recovery_policy: test_ble_recovery_policy.c $(BLE_POLICY_SRC) ../components/ble/include/ble_recovery_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BLE_POLICY_SRC) test_ble_recovery_policy.c -o $@

test_boot_gate_policy: test_boot_gate_policy.c $(BOOT_GATE_POLICY_SRC) ../components/control/include/boot_gate_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BOOT_GATE_POLICY_SRC) test_boot_gate_policy.c -o $@

test: $(TEST_BINS) check
	./test_ble_recovery_policy
	./test_boot_gate_policy

check:
	@python3 check_static.py ..

clean:
	rm -f $(TEST_BINS)
