idf_component_register(SRCS "ble_device.c" "ble_gap.c" "ble_recovery_policy.c" "layout_service.c" "ble_events.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "private_include"
                       REQUIRES bt esp_hid esp_timer keymap drv_loop nvsfuncs control hid_desc tmk_core)
