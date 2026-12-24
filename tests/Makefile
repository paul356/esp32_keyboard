CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O2
INCLUDES = -I../components/ble/include -I../components/control/include
TMK_COMMON_INC = -I../components/tmk_core/common
BLE_POLICY_SRC = ../components/ble/ble_recovery_policy.c
BOOT_GATE_POLICY_SRC = ../components/control/boot_gate_policy.c
MOUSE_REPORT_SRC = ../components/tmk_core/common/mouse_report.c
MOUSEKEY_SRC = ../components/tmk_core/common/mousekey.c
KEY_DEF_SRC = ../components/keymap/key_definitions.c
KEY_DEF_INCLUDES = -Istubs -I../components/keymap/include -I../components/quantum \
                   -I../components/tmk_core/common -I../components/display/include
TEST_BINS = test_ble_recovery_policy test_boot_gate_policy \
            test_mouse_report test_mousekey test_key_definitions

.PHONY: all test check clean

all: $(TEST_BINS)

test_ble_recovery_policy: test_ble_recovery_policy.c $(BLE_POLICY_SRC) ../components/ble/include/ble_recovery_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BLE_POLICY_SRC) test_ble_recovery_policy.c -o $@

test_boot_gate_policy: test_boot_gate_policy.c $(BOOT_GATE_POLICY_SRC) ../components/control/include/boot_gate_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BOOT_GATE_POLICY_SRC) test_boot_gate_policy.c -o $@

test_mouse_report: test_mouse_report.c $(MOUSE_REPORT_SRC) ../components/tmk_core/common/mouse_report.h
	$(CC) $(CFLAGS) $(TMK_COMMON_INC) $(MOUSE_REPORT_SRC) test_mouse_report.c -o $@

test_mousekey: test_mousekey.c $(MOUSEKEY_SRC) ../components/tmk_core/common/mousekey.h
	$(CC) $(CFLAGS) -DNO_PRINT -DNO_DEBUG $(TMK_COMMON_INC) $(MOUSEKEY_SRC) test_mousekey.c -o $@

test_key_definitions: test_key_definitions.c $(KEY_DEF_SRC) stubs/esp_err.h stubs/esp_log.h
	$(CC) $(CFLAGS) $(KEY_DEF_INCLUDES) $(KEY_DEF_SRC) test_key_definitions.c -o $@

test: $(TEST_BINS) check
	./test_ble_recovery_policy
	./test_boot_gate_policy
	./test_mouse_report
	./test_mousekey
	./test_key_definitions

check:
	@python3 check_static.py ..

clean:
	rm -f $(TEST_BINS)
