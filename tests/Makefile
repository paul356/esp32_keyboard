CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O2
INCLUDES = -I../components/ble/include -I../components/control/include
TMK_COMMON_INC = -I../components/tmk_core/common
BLE_POLICY_SRC = ../components/ble/ble_recovery_policy.c
BOOT_GATE_POLICY_SRC = ../components/control/boot_gate_policy.c
MOUSE_REPORT_SRC = ../components/tmk_core/common/mouse_report.c
MOUSEKEY_SRC = ../components/tmk_core/common/mousekey.c
MOUSE_SESSION_SRC = ../components/tmk_core/common/mouse_session.c
MOUSE_MODE_SRC = ../components/tmk_core/common/mouse_mode.c
ACTION_SRC = ../components/tmk_core/common/action.c
ACTION_LAYER_SRC = ../components/tmk_core/common/action_layer.c
KEY_DEF_SRC = ../components/keymap/key_definitions.c
KEY_DEF_INCLUDES = -Istubs -I../components/keymap/include -I../components/quantum \
                   -I../components/tmk_core/common -I../components/display/include
ACTION_INCLUDES = -Istubs -I../components/keymap/include -I../components/quantum \
                  -I../components/quantum/audio -I../components/tmk_core/common \
                  -I../components/display/include -I../components/display/private_include
ACTION_CFLAGS = $(CFLAGS) -Wno-unused-parameter -Wno-type-limits \
                -DMOUSEKEY_ENABLE -DNO_ACTION_TAPPING -DNO_ACTION_ONESHOT \
                -DNO_PRINT -DNO_DEBUG -ffunction-sections -fdata-sections
TEST_BINS = test_ble_recovery_policy test_boot_gate_policy \
            test_mouse_report test_mousekey test_key_definitions test_mouse_actions

.PHONY: all test check clean

all: $(TEST_BINS)

test_ble_recovery_policy: test_ble_recovery_policy.c $(BLE_POLICY_SRC) ../components/ble/include/ble_recovery_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BLE_POLICY_SRC) test_ble_recovery_policy.c -o $@

test_boot_gate_policy: test_boot_gate_policy.c $(BOOT_GATE_POLICY_SRC) ../components/control/include/boot_gate_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BOOT_GATE_POLICY_SRC) test_boot_gate_policy.c -o $@

test_mouse_report: test_mouse_report.c $(MOUSE_REPORT_SRC) ../components/tmk_core/common/mouse_report.h
	$(CC) $(CFLAGS) $(TMK_COMMON_INC) $(MOUSE_REPORT_SRC) test_mouse_report.c -o $@

test_mousekey: test_mousekey.c $(MOUSEKEY_SRC) $(MOUSE_SESSION_SRC) ../components/tmk_core/common/mousekey.h
	$(CC) $(CFLAGS) -DNO_PRINT -DNO_DEBUG $(TMK_COMMON_INC) $(MOUSEKEY_SRC) $(MOUSE_SESSION_SRC) test_mousekey.c -o $@

test_key_definitions: test_key_definitions.c $(KEY_DEF_SRC) stubs/esp_err.h stubs/esp_log.h
	$(CC) $(CFLAGS) $(KEY_DEF_INCLUDES) $(KEY_DEF_SRC) test_key_definitions.c -o $@

test_mouse_actions: test_mouse_actions.c $(ACTION_SRC) $(ACTION_LAYER_SRC) $(MOUSEKEY_SRC) \
                    $(MOUSE_REPORT_SRC) $(MOUSE_MODE_SRC) $(MOUSE_SESSION_SRC)
	$(CC) $(ACTION_CFLAGS) $(ACTION_INCLUDES) $(ACTION_SRC) $(ACTION_LAYER_SRC) \
		$(MOUSEKEY_SRC) $(MOUSE_REPORT_SRC) $(MOUSE_MODE_SRC) $(MOUSE_SESSION_SRC) \
		test_mouse_actions.c -Wl,--gc-sections -o $@

test: $(TEST_BINS) check
	./test_ble_recovery_policy
	./test_boot_gate_policy
	./test_mouse_report
	./test_mousekey
	./test_key_definitions
	./test_mouse_actions

check:
	@python3 check_static.py ..

clean:
	rm -f $(TEST_BINS)
