idf_component_register(SRCS "function_control.c" "boot_gate_policy.c" "report_target_policy.c"
                       INCLUDE_DIRS "include"
                       REQUIRES ble nvsfuncs wifi debug web tmk_core)
