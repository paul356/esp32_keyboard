idf_component_register(SRCS "ble_device.c" "ble_gap.c" "ble_recovery_policy.c" "ble_adv_sequencer.c" "layout_service.c" "ble_events.c"
                            "ble_hid_security.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "private_include"
                       REQUIRES bt esp_hid esp_timer keymap drv_loop nvsfuncs control hid_desc tmk_core password_manager)

# Harden ESP-IDF's BLE HID attribute table for iOS/HOGP without modifying IDF.
# Keep the wrapper object pulled from libble.a even when libesp_hid is linked
# after libble: the wrapped reference only appears after libble is scanned.
target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=esp_ble_gatts_create_attr_tab"
    "-Wl,-u,__wrap_esp_ble_gatts_create_attr_tab")
