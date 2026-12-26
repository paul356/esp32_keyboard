#include <stdint.h>

#include "esp_gatt_defs.h"
#include "esp_gatts_api.h"

/* Separate translation unit so the reference to esp_ble_gatts_create_attr_tab
 * is undefined in this object and GNU ld --wrap can redirect it. */
esp_err_t test_submit_attr_tab(const esp_gatts_attr_db_t *db, esp_gatt_if_t gatts_if,
                               uint16_t max_nb_attr, uint8_t srvc_inst_id)
{
    return esp_ble_gatts_create_attr_tab(db, gatts_if, max_nb_attr, srvc_inst_id);
}
