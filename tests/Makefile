CC ?= gcc
AR ?= ar
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O2
INCLUDES = -I../components/ble/include -I../components/control/include
TMK_COMMON_INC = -I../components/tmk_core/common
BLE_POLICY_SRC = ../components/ble/ble_recovery_policy.c
BLE_SEQUENCER_SRC = ../components/ble/ble_adv_sequencer.c
BOOT_GATE_POLICY_SRC = ../components/control/boot_gate_policy.c
REPORT_TARGET_POLICY_SRC = ../components/control/report_target_policy.c
MOUSE_REPORT_SRC = ../components/tmk_core/common/mouse_report.c
MOUSEKEY_SRC = ../components/tmk_core/common/mousekey.c
MOUSE_SESSION_SRC = ../components/tmk_core/common/mouse_session.c
MOUSE_ROUTING_SRC = ../components/tmk_core/common/esp32s3/keyboard_report.c
HID_DESC_SRC = ../components/hid_desc/hid_desc.c
FIDO_CTAPHID_SRC = ../components/fido/fido_ctaphid.c
FIDO_USB_SRC = ../components/fido/fido_usb.c
FIDO_USB_TEST_WRAP = -Wl,--wrap=fido_ctaphid_handle_packet \
                     -Wl,--wrap=fido_ctaphid_reset \
                     -Wl,--wrap=fido_ctaphid_tick \
                     -Wl,--wrap=fido_ctaphid_claim_dispatch \
                     -Wl,--wrap=fido_ctaphid_complete_dispatch \
                     -Wl,--wrap=fido_ctaphid_complete_dispatch_with \
                     -Wl,--wrap=fido_ctaphid_dispatch_cancelled \
                     -Wl,--wrap=fido_ctaphid_zeroize_dispatch_buffers \
                     -Wl,--wrap=fido_ctaphid_release_dispatch \
                     -Wl,--wrap=fido_ctaphid_set_handler \
                     -Wl,--wrap=fido_ctaphid_enqueue_keepalive \
                     -Wl,--wrap=fido_ctaphid_tx_peek \
                     -Wl,--wrap=fido_ctaphid_tx_pop \
                     -Wl,--wrap=fido_ctaphid_tx_pending \
                     -Wl,--wrap=fido_ctaphid_tx_head_token
FIDO_U2F_SRCS = ../components/fido_u2f/fido_common.c \
                ../components/fido_u2f/fido_crypto.c \
                ../components/fido_u2f/fido_keyhandle.c \
                ../components/fido_u2f/fido_attest.c \
                ../components/fido_u2f/fido_counter.c \
                ../components/fido_u2f/fido_store.c \
                ../components/fido_u2f/fido_u2f.c
FIDO_U2F_INCLUDES = -I../components/fido_u2f/include
FIDO_CTAP2_SRCS = ../components/fido_ctap2/fido_ctap2_cbor.c \
                  ../components/fido_ctap2/fido_ctap2_crypto.c \
                  ../components/fido_ctap2/fido_ctap2_cred.c \
                  ../components/fido_ctap2/fido_ctap2.c \
                  ../components/fido_ctap2/fido_ed25519.c
FIDO_CTAP2_INCLUDES = -I../components/fido_ctap2/include
FIDO_U2F_TEST_CFLAGS = $(CFLAGS) -Wno-unused-function \
                       -DMBEDTLS_CONFIG_FILE='"mbedtls_host_config.h"'
BLE_EVENTS_SRC = ../components/ble/ble_events.c
BLE_SECURITY_SRC = ../components/ble/ble_hid_security.c
FUNCTION_CONTROL_SRC = ../components/control/function_control.c
ACTION_SRC = ../components/tmk_core/common/action.c
ACTION_LAYER_SRC = ../components/tmk_core/common/action_layer.c
KEY_DEF_SRC = ../components/keymap/key_definitions.c
PASSWORD_POLICY_SRC = ../components/password_manager/password_policy.c
PASSWORD_SETUP_POLICY_SRC = ../components/password_manager/password_setup_policy.c
PASSWORD_PICKER_POLICY_SRC = ../components/password_manager/password_picker_policy.c
PASSWORD_VAULT_SRC = ../components/password_manager/password_vault.c
PASSWORD_ADMIN_SRC = ../components/password_manager/password_admin.c
PASSWORD_RESTORE_SRC = ../components/password_manager/password_restore.c
PASSWORD_CRYPTO_SRC = ../components/password_manager/password_crypto_mbedtls.c
PASSWORD_INCLUDES = -I../components/password_manager/include
FUNCTION_KEY_NAMES_SRC = ../components/keymap/function_key_names.c
FUNCTION_KEY_TEST_CFLAGS = $(CFLAGS) -Wno-unused-parameter -DMOUSEKEY_ENABLE \
                          -DNO_ACTION_TAPPING -DNO_ACTION_ONESHOT -DNO_PRINT \
                          -DNO_DEBUG '-DPSTR(x)=x' -include stddef.h
FUNCTION_KEY_TEST_INCLUDES = -Istubs -I../components/keymap/include \
                             -I../components/quantum -I../components/quantum/audio \
                             -I../components/quantum/process_keycode \
                             -I../components/tmk_core/common \
                             -I../components/display/include \
                             -I../components/display/private_include \
                             -I../components/led_ctrl/include -I../components/miscs/include \
                             -I../components/pwr_mgmt/include -I../components/wifi/include \
                             -I../components/hid_desc/include -I../components/ble/include \
                             -I../components/control/include
# Host crypto test: require mbedTLS sources shipped with ESP-IDF and fail
# loudly if they cannot be resolved (never silently skip crypto coverage).
MBEDTLS_HOST_DIR ?= $(firstword $(wildcard $(IDF_PATH)/components/mbedtls/mbedtls \
                    $(HOME)/esp/esp-idf-paul356/components/mbedtls/mbedtls \
                    $(HOME)/esp/esp-idf*/components/mbedtls/mbedtls \
                    /opt/esp/idf/components/mbedtls/mbedtls))
MBEDTLS_HOST_SRCS = \
    $(MBEDTLS_HOST_DIR)/library/aes.c \
    $(MBEDTLS_HOST_DIR)/library/cipher.c \
    $(MBEDTLS_HOST_DIR)/library/cipher_wrap.c \
    $(MBEDTLS_HOST_DIR)/library/gcm.c \
    $(MBEDTLS_HOST_DIR)/library/md.c \
    $(MBEDTLS_HOST_DIR)/library/pkcs5.c \
    $(MBEDTLS_HOST_DIR)/library/sha256.c \
    $(MBEDTLS_HOST_DIR)/library/constant_time.c \
    $(MBEDTLS_HOST_DIR)/library/platform_util.c \
    $(MBEDTLS_HOST_DIR)/library/platform.c \
    $(MBEDTLS_HOST_DIR)/library/bignum.c \
    $(MBEDTLS_HOST_DIR)/library/bignum_core.c \
    $(MBEDTLS_HOST_DIR)/library/ecp.c \
    $(MBEDTLS_HOST_DIR)/library/ecp_curves.c \
    $(MBEDTLS_HOST_DIR)/library/ecdsa.c \
    $(MBEDTLS_HOST_DIR)/library/hmac_drbg.c \
    $(MBEDTLS_HOST_DIR)/library/asn1parse.c \
    $(MBEDTLS_HOST_DIR)/library/asn1write.c \
    $(MBEDTLS_HOST_DIR)/library/oid.c \
    $(MBEDTLS_HOST_DIR)/library/pk.c \
    $(MBEDTLS_HOST_DIR)/library/pk_ecc.c \
    $(MBEDTLS_HOST_DIR)/library/pkparse.c \
    $(MBEDTLS_HOST_DIR)/library/pkwrite.c \
    $(MBEDTLS_HOST_DIR)/library/pk_wrap.c \
    $(MBEDTLS_HOST_DIR)/library/x509.c \
    $(MBEDTLS_HOST_DIR)/library/x509_create.c \
    $(MBEDTLS_HOST_DIR)/library/x509_crt.c \
    $(MBEDTLS_HOST_DIR)/library/x509write.c \
    $(MBEDTLS_HOST_DIR)/library/x509write_crt.c
KEY_DEF_INCLUDES = -Istubs -I../components/keymap/include -I../components/quantum \
                   -I../components/tmk_core/common -I../components/display/include
ACTION_INCLUDES = -Istubs -I../components/keymap/include -I../components/quantum \
                  -I../components/quantum/audio -I../components/tmk_core/common \
                  -I../components/display/include -I../components/display/private_include
ACTION_CFLAGS = $(CFLAGS) -Wno-unused-parameter -Wno-type-limits \
                -DMOUSEKEY_ENABLE -DNO_ACTION_TAPPING -DNO_ACTION_ONESHOT \
                -DNO_PRINT -DNO_DEBUG -ffunction-sections -fdata-sections
MENU_STATE_TEST_INCLUDES = -Istubs -I../components/display/include \
                           -I../components/display/private_include
TEST_BINS = test_ble_recovery_policy test_ble_adv_fsm test_ble_adv_sequencer test_boot_gate_policy test_report_target_policy \
            test_ble_report_map test_ble_events_routing test_ble_hid_security test_ble_hid_security_link \
            test_password_layout \
            test_mouse_report test_mousekey test_mouse_routing test_key_definitions test_mouse_actions \
            test_password_manager test_password_admin test_password_backup test_password_restore test_password_setup_policy \
            test_password_picker_policy test_function_key test_menu_state_timeout \
            test_menu_enter_feedback test_password_gui_timeout test_fido_ui \
            test_fido_ctaphid test_fido_usb test_fido_ctap2_cbor \
            test_fido_ed25519
MBEDTLS_HOST_OK := $(and $(MBEDTLS_HOST_DIR),$(wildcard $(MBEDTLS_HOST_DIR)/include/mbedtls/gcm.h),$(wildcard $(MBEDTLS_HOST_DIR)/library/gcm.c))
ifeq ($(MBEDTLS_HOST_OK),)
TEST_BINS += test_password_crypto_unavailable test_fido_crypto_unavailable
CRYPTO_TEST_CMD = ./test_password_crypto_unavailable
FIDO_CRYPTO_TEST_CMD = ./test_fido_crypto_unavailable
else
TEST_BINS += test_password_crypto test_fido_keyhandle test_fido_attest \
             test_fido_store test_fido_u2f test_fido_service test_fido_ctap2
CRYPTO_TEST_CMD = ./test_password_crypto
FIDO_CRYPTO_TEST_CMD = ./test_fido_keyhandle && ./test_fido_attest && \
                      ./test_fido_store && ./test_fido_u2f && \
                      ./test_fido_service && ./test_fido_ctap2
endif

.PHONY: all test check clean profile-password test_password_crypto_unavailable \
        test_fido_crypto_unavailable

all: $(TEST_BINS)

test_ble_recovery_policy: test_ble_recovery_policy.c $(BLE_POLICY_SRC) ../components/ble/include/ble_recovery_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BLE_POLICY_SRC) test_ble_recovery_policy.c -o $@

test_ble_adv_fsm: test_ble_adv_fsm.c $(BLE_POLICY_SRC) ../components/ble/include/ble_recovery_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BLE_POLICY_SRC) test_ble_adv_fsm.c -o $@

test_ble_adv_sequencer: test_ble_adv_sequencer.c $(BLE_POLICY_SRC) $(BLE_SEQUENCER_SRC) \
                        ../components/ble/include/ble_recovery_policy.h \
                        ../components/ble/include/ble_adv_sequencer.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BLE_POLICY_SRC) $(BLE_SEQUENCER_SRC) \
		test_ble_adv_sequencer.c -o $@

test_boot_gate_policy: test_boot_gate_policy.c $(BOOT_GATE_POLICY_SRC) ../components/control/include/boot_gate_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(BOOT_GATE_POLICY_SRC) test_boot_gate_policy.c -o $@

test_report_target_policy: test_report_target_policy.c $(REPORT_TARGET_POLICY_SRC) \
                           ../components/control/include/report_target_policy.h
	$(CC) $(CFLAGS) $(INCLUDES) $(REPORT_TARGET_POLICY_SRC) test_report_target_policy.c -o $@

test_password_layout: test_password_layout.c ../components/display/include/password_layout.h \
                      ../components/display/include/display_hardware_info.h
	$(CC) $(CFLAGS) -I../components/display/include test_password_layout.c -o $@

test_mouse_report: test_mouse_report.c $(MOUSE_REPORT_SRC) ../components/tmk_core/common/mouse_report.h
	$(CC) $(CFLAGS) $(TMK_COMMON_INC) $(MOUSE_REPORT_SRC) test_mouse_report.c -o $@

test_mousekey: test_mousekey.c $(MOUSEKEY_SRC) $(MOUSE_SESSION_SRC) ../components/tmk_core/common/mousekey.h
	$(CC) $(CFLAGS) -DNO_PRINT -DNO_DEBUG $(TMK_COMMON_INC) $(MOUSEKEY_SRC) $(MOUSE_SESSION_SRC) test_mousekey.c -o $@

test_key_definitions: test_key_definitions.c $(KEY_DEF_SRC) $(FUNCTION_KEY_NAMES_SRC) \
                      stubs/esp_err.h stubs/esp_log.h
	$(CC) $(CFLAGS) $(KEY_DEF_INCLUDES) $(KEY_DEF_SRC) $(FUNCTION_KEY_NAMES_SRC) \
		test_key_definitions.c -o $@

test_password_picker_policy: test_password_picker_policy.c $(PASSWORD_PICKER_POLICY_SRC) $(PASSWORD_POLICY_SRC) \
                             ../components/password_manager/include/password_picker_policy.h
	$(CC) $(CFLAGS) $(PASSWORD_INCLUDES) $(PASSWORD_POLICY_SRC) $(PASSWORD_PICKER_POLICY_SRC) \
		test_password_picker_policy.c -o $@

test_function_key: test_function_key.c ../components/keymap/keymap.c \
                   ../components/keymap/function_key.c $(FUNCTION_KEY_NAMES_SRC) \
                   stubs/esp_err.h stubs/esp_log.h stubs/esp_event.h \
                   stubs/esp_wifi.h stubs/esp_gap_ble_api.h
	$(CC) $(FUNCTION_KEY_TEST_CFLAGS) $(FUNCTION_KEY_TEST_INCLUDES) \
		../components/keymap/keymap.c ../components/keymap/function_key.c \
		$(FUNCTION_KEY_NAMES_SRC) test_function_key.c -o $@

test_menu_state_timeout: test_menu_state_timeout.c \
                         ../components/display/menu_state_machine.c \
                         ../components/display/menu_enter_feedback.c \
                         ../components/display/keyboard_gui_password_picker.c \
                         ../components/display/private_include/menu_state_machine.h \
                         ../components/display/private_include/menu_enter_feedback.h \
                         ../components/display/private_include/keyboard_gui_widgets.h \
                         ../components/display/private_include/keyboard_gui_internal.h \
                         stubs/esp_err.h stubs/esp_log.h stubs/lvgl.h \
                         stubs/esp_timer.h stubs/esp_heap_caps.h stubs/hal_ble.h
	$(CC) $(CFLAGS) $(MENU_STATE_TEST_INCLUDES) \
		../components/display/menu_state_machine.c \
		../components/display/menu_enter_feedback.c \
		../components/display/keyboard_gui_password_picker.c \
		test_menu_state_timeout.c -o $@

test_menu_enter_feedback: test_menu_enter_feedback.c \
                          ../components/display/menu_state_machine.c \
                          ../components/display/menu_enter_feedback.c \
                          ../components/display/gui_refresh_scheduler.c \
                          ../components/display/private_include/menu_state_machine.h \
                          ../components/display/private_include/menu_enter_feedback.h \
                          ../components/display/private_include/gui_refresh_scheduler.h \
                          ../components/display/private_include/keyboard_gui_widgets.h \
                          ../components/display/private_include/keyboard_gui_internal.h \
                          stubs/esp_err.h stubs/esp_log.h stubs/lvgl.h \
                          stubs/esp_timer.h stubs/esp_heap_caps.h stubs/hal_ble.h
	$(CC) $(CFLAGS) $(MENU_STATE_TEST_INCLUDES) \
		../components/display/menu_state_machine.c \
		../components/display/menu_enter_feedback.c \
		../components/display/gui_refresh_scheduler.c \
		test_menu_enter_feedback.c -o $@

FIDO_GUI_TEST_SRC = ../components/display/fido_ui.c \
                     ../components/display/keyboard_gui_fido.c \
                     ../components/display/keyboard_gui.c \
                     ../components/display/menu_state_machine.c \
                     ../components/display/menu_enter_feedback.c \
                     ../components/display/gui_refresh_scheduler.c
FIDO_GUI_TEST_INCLUDES = $(MENU_STATE_TEST_INCLUDES) \
                         -I../components/drv_loop/include \
                         -I../components/keymap/include \
                         -I../components/tmk_core/common \
                         -I../components/quantum \
                         -I../components/control/include \
                         -I../components/ble/include \
                         -I../components/miscs/include \
                         -I../components/led_ctrl/include \
                         -I../components/pwr_mgmt/include \
                         -I../components/wifi/include \
                         -I../components/hid_desc/include

FIDO_GUI_TEST_CFLAGS = $(CFLAGS) -Wno-unused-parameter -DFIDO_UI_TEST_HOOKS
test_fido_ui: test_fido_ui.c $(FIDO_GUI_TEST_SRC) \
              ../components/display/include/fido_ui.h \
              ../components/display/include/fido_layout.h \
              ../components/display/private_include/menu_state_machine.h \
              ../components/display/private_include/menu_enter_feedback.h \
              ../components/display/private_include/keyboard_gui_widgets.h \
              ../components/display/private_include/keyboard_gui_internal.h \
              stubs/esp_err.h stubs/esp_log.h stubs/esp_check.h stubs/lvgl.h \
              stubs/esp_timer.h stubs/esp_heap_caps.h stubs/hal_ble.h
	$(CC) $(FIDO_GUI_TEST_CFLAGS) $(FIDO_GUI_TEST_INCLUDES) $(FIDO_GUI_TEST_SRC) \
		test_fido_ui.c -o $@

PASSWORD_GUI_TEST_SRC = ../components/display/keyboard_gui_passwords.c \
                        $(PASSWORD_POLICY_SRC) $(PASSWORD_SETUP_POLICY_SRC) \
                        $(PASSWORD_PICKER_POLICY_SRC)
test_password_gui_timeout: test_password_gui_timeout.c \
                           ../components/display/menu_state_machine.c \
                           ../components/display/menu_enter_feedback.c \
                           ../components/display/keyboard_gui_password_picker.c \
                           $(PASSWORD_GUI_TEST_SRC) \
                           ../components/display/private_include/menu_state_machine.h \
                           ../components/display/private_include/menu_enter_feedback.h \
                           ../components/display/private_include/keyboard_gui_widgets.h \
                           ../components/display/private_include/keyboard_gui_internal.h \
                           stubs/esp_err.h stubs/esp_log.h stubs/lvgl.h \
                           stubs/esp_timer.h stubs/esp_heap_caps.h stubs/hal_ble.h
	$(CC) $(CFLAGS) $(MENU_STATE_TEST_INCLUDES) $(PASSWORD_INCLUDES) \
		../components/display/menu_state_machine.c \
		../components/display/menu_enter_feedback.c \
		../components/display/keyboard_gui_password_picker.c \
		$(PASSWORD_GUI_TEST_SRC) \
		test_password_gui_timeout.c -o $@

test_mouse_actions: test_mouse_actions.c $(ACTION_SRC) $(ACTION_LAYER_SRC) $(MOUSEKEY_SRC) \
                    $(MOUSE_REPORT_SRC) $(MOUSE_SESSION_SRC)
	$(CC) $(ACTION_CFLAGS) $(ACTION_INCLUDES) $(ACTION_SRC) $(ACTION_LAYER_SRC) \
		$(MOUSEKEY_SRC) $(MOUSE_REPORT_SRC) $(MOUSE_SESSION_SRC) \
		test_mouse_actions.c -Wl,--gc-sections -o $@

MOUSE_ROUTING_CFLAGS = $(CFLAGS) -Wno-unused-parameter -Wno-sign-compare \
                       -DMOUSEKEY_ENABLE -DNO_PRINT -DNO_DEBUG \
                       -ffunction-sections -fdata-sections -include stdio.h
MOUSE_ROUTING_INCLUDES = -Istubs -I../components/keymap/include \
                         -I../components/quantum -I../components/tmk_core/common \
                         -I../components/tmk_core/common/esp32s3 \
                         -I../components/display/include \
                         -I../components/control/include \
                         -I../components/nvsfuncs/include -I../components/debug/include \
                         -I../components/drv_loop/include -I../components/web/include \
                         -I../components/hid_desc/include -I../components/ble/include \
                         -I../components/led_ctrl/include -I../components/miscs/include \
                         -I../components/wifi/include

test_ble_report_map: test_ble_report_map.c $(HID_DESC_SRC) stubs/tinyusb.h \
                     ../components/hid_desc/include/hid_desc.h \
                     ../components/fido/include/fido_usb.h \
                     ../components/fido/include/fido_ctaphid.h
	$(CC) $(CFLAGS) -Wno-unused-parameter -DNKRO_ENABLE -DMOUSEKEY_ENABLE -D__ESP32S3__ \
		-Istubs -I../components/hid_desc/include -I../components/fido/include \
		-I../components/tmk_core/common -I../components/quantum \
		$(HID_DESC_SRC) test_ble_report_map.c -o $@

test_fido_ctaphid: test_fido_ctaphid.c $(FIDO_CTAPHID_SRC) \
                   ../components/fido/include/fido_ctaphid.h
	$(CC) $(CFLAGS) -I../components/fido/include $(FIDO_CTAPHID_SRC) \
		test_fido_ctaphid.c -o $@

test_fido_usb: test_fido_usb.c $(FIDO_USB_SRC) $(FIDO_CTAPHID_SRC) \
               ../components/fido/include/fido_ctaphid.h \
               ../components/fido/include/fido_usb.h \
               stubs/freertos/FreeRTOS.h stubs/esp_random.h stubs/esp_timer.h \
               stubs/tinyusb.h
	$(CC) $(CFLAGS) -Istubs -I../components/fido/include $(FIDO_USB_TEST_WRAP) \
		$(FIDO_USB_SRC) $(FIDO_CTAPHID_SRC) test_fido_usb.c -o $@

test_fido_keyhandle: test_fido_keyhandle.c $(FIDO_U2F_SRCS) \
                     ../components/fido_u2f/include/fido_keyhandle.h \
                     ../components/fido_u2f/include/fido_crypto.h \
                     mbedtls_host_config.h
	$(CC) $(FIDO_U2F_TEST_CFLAGS) -I. $(FIDO_U2F_INCLUDES) \
		-I$(MBEDTLS_HOST_DIR)/include $(FIDO_U2F_SRCS) $(MBEDTLS_HOST_SRCS) \
		test_fido_keyhandle.c -o $@

test_fido_attest: test_fido_attest.c $(FIDO_U2F_SRCS) \
                   ../components/fido_u2f/include/fido_attest.h \
                   ../components/fido_u2f/include/fido_crypto.h \
                   mbedtls_host_config.h
	$(CC) $(FIDO_U2F_TEST_CFLAGS) -I. $(FIDO_U2F_INCLUDES) \
		-I$(MBEDTLS_HOST_DIR)/include $(FIDO_U2F_SRCS) $(MBEDTLS_HOST_SRCS) \
		test_fido_attest.c -o $@

test_fido_store: test_fido_store.c $(FIDO_U2F_SRCS) \
                 ../components/fido_u2f/include/fido_store.h \
                 ../components/fido_u2f/include/fido_counter.h \
                 mbedtls_host_config.h
	$(CC) $(FIDO_U2F_TEST_CFLAGS) -I. $(FIDO_U2F_INCLUDES) \
		-I$(MBEDTLS_HOST_DIR)/include $(FIDO_U2F_SRCS) $(MBEDTLS_HOST_SRCS) \
		test_fido_store.c -o $@

test_fido_u2f: test_fido_u2f.c $(FIDO_U2F_SRCS) \
               ../components/fido_u2f/include/fido_u2f.h \
               ../components/fido_u2f/include/fido_store.h \
               ../components/fido_u2f/include/fido_attest.h \
               mbedtls_host_config.h
	$(CC) $(FIDO_U2F_TEST_CFLAGS) -I. $(FIDO_U2F_INCLUDES) \
		-I$(MBEDTLS_HOST_DIR)/include $(FIDO_U2F_SRCS) $(MBEDTLS_HOST_SRCS) \
		test_fido_u2f.c -o $@

test_fido_ctap2_cbor: test_fido_ctap2_cbor.c \
                      ../components/fido_ctap2/fido_ctap2_cbor.c \
                      ../components/fido_ctap2/include/fido_ctap2_cbor.h
	$(CC) $(CFLAGS) -I../components/fido_ctap2/include \
		../components/fido_ctap2/fido_ctap2_cbor.c test_fido_ctap2_cbor.c \
		-o $@

test_fido_ed25519: test_fido_ed25519.c ../components/fido_ctap2/fido_ed25519.c \
                   ../components/fido_ctap2/include/fido_ed25519.h
	$(CC) $(CFLAGS) -I../components/fido_ctap2/include \
		../components/fido_ctap2/fido_ed25519.c test_fido_ed25519.c -o $@

test_fido_ctap2: test_fido_ctap2.c $(FIDO_U2F_SRCS) $(FIDO_CTAP2_SRCS) \
                 ../components/fido_ctap2/include/fido_ctap2.h \
                 ../components/fido_ctap2/include/fido_ctap2_cbor.h \
                 ../components/fido_ctap2/include/fido_ctap2_crypto.h \
                 ../components/fido_ctap2/include/fido_ctap2_cred.h \
                 mbedtls_host_config.h
	$(CC) $(FIDO_U2F_TEST_CFLAGS) -I. $(FIDO_U2F_INCLUDES) \
		$(FIDO_CTAP2_INCLUDES) -I$(MBEDTLS_HOST_DIR)/include \
		$(FIDO_U2F_SRCS) $(FIDO_CTAP2_SRCS) $(MBEDTLS_HOST_SRCS) \
		test_fido_ctap2.c -o $@

test_fido_service: test_fido_service.c ../components/fido_service/fido_service_core.c \
                   ../components/fido_service/include/fido_service_core.h \
                   ../components/fido/include/fido_ctaphid.h \
                   mbedtls_host_config.h
	$(CC) $(FIDO_U2F_TEST_CFLAGS) -I. $(FIDO_U2F_INCLUDES) $(FIDO_CTAP2_INCLUDES) \
		-I../components/fido_service/include -I../components/fido/include \
		-I$(MBEDTLS_HOST_DIR)/include \
		../components/fido_service/fido_service_core.c $(FIDO_U2F_SRCS) \
		$(FIDO_CTAP2_SRCS) $(MBEDTLS_HOST_SRCS) test_fido_service.c -o $@

test_ble_events_routing: test_ble_events_routing.c $(BLE_EVENTS_SRC) \
                         stubs/hal_ble.h stubs/esp_hidd.h stubs/esp_event.h \
                         stubs_ble/ble_gap.h stubs_ble/esp32s3/keyboard_report.h
	$(CC) $(CFLAGS) -Wno-unused-parameter -DNKRO_ENABLE -DMOUSEKEY_ENABLE -D__ESP32S3__ \
		-Istubs -Istubs_ble -I../components/ble/include \
		-I../components/ble/private_include -I../components/hid_desc/include \
		-I../components/tmk_core/common -I../components/drv_loop/include \
		$(BLE_EVENTS_SRC) test_ble_events_routing.c -o $@

test_ble_hid_security: test_ble_hid_security.c $(BLE_SECURITY_SRC) \
                       stubs/esp_gatt_defs.h stubs/esp_gatts_api.h stubs/esp_log.h
	$(CC) $(CFLAGS) -Istubs -I../components/ble/private_include \
		$(BLE_SECURITY_SRC) test_ble_hid_security.c -o $@

BLE_SECURITY_LINK_CFLAGS = $(CFLAGS) -Istubs -I../components/ble/private_include
BLE_SECURITY_WRAP_OBJ = test_ble_hid_security_wrap.o
BLE_SECURITY_WRAP_AR = libtest_ble_hid_security.a

$(BLE_SECURITY_WRAP_OBJ): $(BLE_SECURITY_SRC) ../components/ble/private_include/ble_hid_security.h \
                          stubs/esp_gatt_defs.h stubs/esp_gatts_api.h stubs/esp_log.h
	$(CC) $(BLE_SECURITY_LINK_CFLAGS) -c $(BLE_SECURITY_SRC) -o $@

$(BLE_SECURITY_WRAP_AR): $(BLE_SECURITY_WRAP_OBJ)
	$(AR) rcs $@ $<

test_ble_hid_security_link_caller.o: test_ble_hid_security_link_caller.c stubs/esp_gatt_defs.h \
                                     stubs/esp_gatts_api.h
	$(CC) $(BLE_SECURITY_LINK_CFLAGS) -c test_ble_hid_security_link_caller.c -o $@

test_ble_hid_security_link.o: test_ble_hid_security_link.c stubs/esp_gatt_defs.h stubs/esp_gatts_api.h
	$(CC) $(BLE_SECURITY_LINK_CFLAGS) -c test_ble_hid_security_link.c -o $@

# Mirror the firmware archive order: put the wrapper archive before the caller
# object so -Wl,-u,__wrap_esp_ble_gatts_create_attr_tab is required to pull it.
test_ble_hid_security_link: $(BLE_SECURITY_WRAP_AR) test_ble_hid_security_link_caller.o \
                            test_ble_hid_security_link.o
	$(CC) $(BLE_SECURITY_LINK_CFLAGS) \
		-Wl,--wrap=esp_ble_gatts_create_attr_tab \
		-Wl,-u,__wrap_esp_ble_gatts_create_attr_tab \
		$(BLE_SECURITY_WRAP_AR) test_ble_hid_security_link_caller.o \
		test_ble_hid_security_link.o -o $@

test_mouse_routing: test_mouse_routing.c $(MOUSE_ROUTING_SRC) $(FUNCTION_CONTROL_SRC) \
                    $(MOUSEKEY_SRC) $(MOUSE_REPORT_SRC) $(MOUSE_SESSION_SRC) \
                    $(REPORT_TARGET_POLICY_SRC) stubs/tinyusb.h \
                    stubs/freertos/FreeRTOS.h stubs/freertos/task.h stubs/hal_ble.h \
                    stubs/nvs.h stubs/esp_random.h stubs/esp_gap_ble_api.h
	$(CC) $(MOUSE_ROUTING_CFLAGS) $(MOUSE_ROUTING_INCLUDES) \
		$(MOUSE_ROUTING_SRC) $(FUNCTION_CONTROL_SRC) $(MOUSEKEY_SRC) $(MOUSE_REPORT_SRC) \
		$(MOUSE_SESSION_SRC) $(REPORT_TARGET_POLICY_SRC) test_mouse_routing.c \
		-Wl,--gc-sections -o $@

test_password_manager: test_password_manager.c $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
                      ../components/password_manager/include/password_policy.h \
                      ../components/password_manager/include/password_vault.h
	$(CC) $(CFLAGS) $(PASSWORD_INCLUDES) $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
		test_password_manager.c -o $@

test_password_backup: test_password_backup.c $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
                     ../components/password_manager/password_backup.c \
                     ../components/password_manager/include/password_backup.h \
                     ../components/password_manager/include/password_policy.h \
                     ../components/password_manager/include/password_vault.h
	$(CC) $(CFLAGS) $(PASSWORD_INCLUDES) $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
		../components/password_manager/password_backup.c test_password_backup.c -o $@

test_password_admin: test_password_admin.c $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
                     $(PASSWORD_ADMIN_SRC) ../components/password_manager/password_backup.c \
                     ../components/password_manager/include/password_admin.h \
                     ../components/password_manager/include/password_backup.h \
                     ../components/password_manager/include/password_policy.h \
                     ../components/password_manager/include/password_vault.h
	$(CC) $(CFLAGS) $(PASSWORD_INCLUDES) $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
		../components/password_manager/password_backup.c \
		$(PASSWORD_ADMIN_SRC) test_password_admin.c -o $@

test_password_restore: test_password_restore.c $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
                       ../components/password_manager/password_backup.c $(PASSWORD_ADMIN_SRC) \
                       $(PASSWORD_RESTORE_SRC) \
                       ../components/password_manager/include/password_restore.h \
                       ../components/password_manager/include/password_admin.h \
                       ../components/password_manager/include/password_backup.h \
                       ../components/password_manager/include/password_policy.h \
                       ../components/password_manager/include/password_vault.h
	$(CC) $(CFLAGS) $(PASSWORD_INCLUDES) $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
		../components/password_manager/password_backup.c $(PASSWORD_ADMIN_SRC) \
		$(PASSWORD_RESTORE_SRC) test_password_restore.c -o $@

test_password_setup_policy: test_password_setup_policy.c $(PASSWORD_SETUP_POLICY_SRC) \
                            ../components/password_manager/include/password_setup_policy.h \
                            ../components/password_manager/include/password_policy.h
	$(CC) $(CFLAGS) $(PASSWORD_INCLUDES) $(PASSWORD_SETUP_POLICY_SRC) \
		test_password_setup_policy.c -o $@

test_password_crypto: test_password_crypto.c $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
                      $(PASSWORD_CRYPTO_SRC) mbedtls_host_config.h
	$(CC) $(CFLAGS) -Wno-unused-function -DMBEDTLS_CONFIG_FILE='"mbedtls_host_config.h"' \
		-I. $(PASSWORD_INCLUDES) -I$(MBEDTLS_HOST_DIR)/include \
		$(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) $(PASSWORD_CRYPTO_SRC) \
		$(MBEDTLS_HOST_SRCS) test_password_crypto.c -o $@

# Reproducible host profiling harness: make -C tests profile-password
test_password_profile: test_password_profile.c $(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) \
                      $(PASSWORD_CRYPTO_SRC) mbedtls_host_config.h
	$(CC) $(CFLAGS) -Wno-unused-function -DMBEDTLS_CONFIG_FILE='"mbedtls_host_config.h"' \
		-I. $(PASSWORD_INCLUDES) -I$(MBEDTLS_HOST_DIR)/include \
		$(PASSWORD_POLICY_SRC) $(PASSWORD_VAULT_SRC) $(PASSWORD_CRYPTO_SRC) \
		$(MBEDTLS_HOST_SRCS) test_password_profile.c -o $@

profile-password: test_password_profile
	./test_password_profile

test: $(TEST_BINS) check
	./test_ble_recovery_policy
	./test_ble_adv_fsm
	./test_ble_adv_sequencer
	./test_boot_gate_policy
	./test_report_target_policy
	./test_ble_report_map
	./test_ble_events_routing
	./test_ble_hid_security
	./test_ble_hid_security_link
	./test_password_layout
	./test_mouse_report
	./test_mousekey
	./test_mouse_routing
	./test_key_definitions
	./test_mouse_actions
	./test_password_manager
	./test_password_admin
	./test_password_backup
	./test_password_restore
	./test_password_setup_policy
	./test_password_picker_policy
	./test_function_key
	./test_menu_state_timeout
	./test_menu_enter_feedback
	./test_password_gui_timeout
	./test_fido_ui
	./test_fido_ctaphid
	./test_fido_usb
	./test_fido_ctap2_cbor
	./test_fido_ed25519
	$(CRYPTO_TEST_CMD)
	$(FIDO_CRYPTO_TEST_CMD)

check:
	@python3 check_static.py ..

test_password_crypto_unavailable:
	@echo "ERROR: mbedTLS host sources not found under MBEDTLS_HOST_DIR='$(MBEDTLS_HOST_DIR)'." >&2
	@echo "Set MBEDTLS_HOST_DIR to ESP-IDF's components/mbedtls/mbedtls (with include/mbedtls/gcm.h and library/gcm.c)." >&2
	@exit 1

test_fido_crypto_unavailable:
	@echo "ERROR: mbedTLS host sources not found for FIDO U2F tests under MBEDTLS_HOST_DIR='$(MBEDTLS_HOST_DIR)'." >&2
	@echo "Set MBEDTLS_HOST_DIR to ESP-IDF's components/mbedtls/mbedtls (with include/mbedtls/ecdsa.h and library/ecdsa.c)." >&2
	@exit 1

clean:
	rm -f $(TEST_BINS) test_password_crypto test_fido_keyhandle test_fido_attest \
		test_fido_store test_fido_u2f test_fido_service test_fido_ctap2 \
		test_password_profile $(BLE_SECURITY_WRAP_OBJ) \
		$(BLE_SECURITY_WRAP_AR) test_ble_hid_security_link.o \
		test_ble_hid_security_link_caller.o
