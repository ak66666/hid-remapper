#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "driver/gpio.h"
#include "esp_bt.h"
#include "esp_bt_defs.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gatt_defs.h"
#include "esp_gattc_api.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "tinyusb.h"
#include "class/hid/hid_device.h"
#undef HID_USAGE_CONSUMER_CONTROL

#include "esp_hidh.h"
#include "esp_hidh_gattc.h"

#include "config.h"
#include "descriptor_parser.h"
#include "globals.h"
#include "our_descriptor.h"
#include "platform.h"
#include "remapper.h"
#include "st7735_status.h"

static const char* TAG = "remapper_s3";

#define MAX_BLE_CONNS 4

#ifndef MIN
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#endif

#include "esp_mac.h"

static char usb_serial_str[17] = "ESP32S3-00000000";

void get_unique_device_id(uint8_t out_id[8]) {
    memset(out_id, 0, 8);
    esp_efuse_mac_get_default(out_id);
}

static SemaphoreHandle_t mutexes[(uint8_t) MutexId::N];
static SemaphoreHandle_t get_report_mutex;
static uint8_t get_report_buf[64];
static bool get_report_response_ready = false;

static volatile bool bonds_changed_pending = false;
static volatile bool scanning = false;
static volatile bool peers_only = true;
static volatile uint32_t pending_scan_duration = 0;
static volatile bool pending_connect = false;
static volatile uint32_t scan_adv_count = 0;
static volatile uint32_t scan_hid_count = 0;
static char last_ble_note[24] = "Scanning...";
static volatile uint16_t last_desc_size = 0;
static volatile uint32_t rx_packet_count = 0;

static esp_bd_addr_t pending_connect_bda;
static esp_ble_addr_type_t pending_connect_addr_type;


static volatile bool fresh_pairing = false;

struct ble_slot_t {
    bool active;
    esp_bd_addr_t bda;
    esp_ble_addr_type_t addr_type;
    esp_hidh_dev_t* hid_dev;
};
static ble_slot_t ble_slots[MAX_BLE_CONNS];

struct queued_report_t {
    uint16_t interface;
    uint8_t report_id;
    uint8_t len;
    uint8_t data[65];
};

struct queued_descriptor_t {
    uint16_t size;
    uint16_t interface;
    uint8_t hub_port;
    uint16_t vid;
    uint16_t pid;
    uint8_t data[512];
};

struct queued_set_report_t {
    uint8_t interface;
    uint8_t report_id;
    uint16_t len;
    uint8_t data[64];
};

static QueueHandle_t report_q;
static QueueHandle_t descriptor_q;
static QueueHandle_t disconnected_q;
static QueueHandle_t set_report_q;

void my_mutexes_init() {
    for (int i = 0; i < (int) MutexId::N; i++) {
        mutexes[i] = xSemaphoreCreateMutex();
    }
    get_report_mutex = xSemaphoreCreateMutex();
}

void my_mutex_enter(MutexId id) {
    xSemaphoreTake(mutexes[(uint8_t) id], portMAX_DELAY);
}

void my_mutex_exit(MutexId id) {
    xSemaphoreGive(mutexes[(uint8_t) id]);
}

uint64_t get_time() {
    return (uint64_t) esp_timer_get_time();
}

void interval_override_updated() {}
void set_gpio_inout_masks(uint32_t in_mask, uint32_t out_mask) { (void) in_mask; (void) out_mask; }

void queue_out_report(uint16_t interface, uint8_t report_id, const uint8_t* buffer, uint8_t len) {
    uint8_t idx = (interface >> 8) & 0xFF;
    if (idx < MAX_BLE_CONNS && ble_slots[idx].active && ble_slots[idx].hid_dev != nullptr) {
        esp_hidh_dev_output_set(ble_slots[idx].hid_dev, 0, report_id, (uint8_t*) buffer, len);
    }
}

void queue_set_feature_report(uint16_t interface, uint8_t report_id, const uint8_t* buffer, uint8_t len) {
    uint8_t idx = (interface >> 8) & 0xFF;
    if (idx < MAX_BLE_CONNS && ble_slots[idx].active && ble_slots[idx].hid_dev != nullptr) {
        esp_hidh_dev_feature_set(ble_slots[idx].hid_dev, 0, report_id, (uint8_t*) buffer, len);
    }
}

void queue_get_feature_report(uint16_t interface, uint8_t report_id, uint8_t len) {
    (void) interface; (void) report_id; (void) len;
}

void reset_to_bootloader() { esp_restart(); }
void flash_b_side() {}

void do_persist_config(uint8_t* buffer) {
    nvs_handle_t h;
    if (nvs_open("remapper", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "config", buffer, PERSISTED_CONFIG_SIZE);
        nvs_commit(h);
        nvs_close(h);
    }
}

void do_persist_auth(const uint8_t* buffer, size_t len) {
    nvs_handle_t h;
    if (nvs_open("remapper", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "auth", buffer, len);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void load_persisted_nvs() {
    nvs_handle_t h;
    if (nvs_open("remapper", NVS_READONLY, &h) != ESP_OK) return;
    static uint8_t cfg_buf[PERSISTED_CONFIG_SIZE];
    size_t cfg_len = sizeof(cfg_buf);
    if (nvs_get_blob(h, "config", cfg_buf, &cfg_len) == ESP_OK && cfg_len == PERSISTED_CONFIG_SIZE) {
        load_config(cfg_buf);
    }
    persisted_auth_t auth_buf = { 0 };
    size_t auth_len = sizeof(auth_buf);
    if (nvs_get_blob(h, "auth", &auth_buf, &auth_len) == ESP_OK && auth_len == sizeof(auth_buf)) {
        load_auth_config((const uint8_t*) &auth_buf, auth_len);
    }
    nvs_close(h);
}

static void request_ble_scan(uint32_t duration_sec) {
    pending_scan_duration = duration_sec;
    if (scanning) {
        esp_ble_gap_stop_scanning();
    } else {
        scanning = true;
        esp_ble_gap_start_scanning(duration_sec);
    }
}

void pair_new_device() {
    scan_adv_count = 0;
    scan_hid_count = 0;
    snprintf(last_ble_note, sizeof(last_ble_note), "Scanning...");
    peers_only = false;
    fresh_pairing = true;
    request_ble_scan(60);
}


void clear_bonds() {
    int dev_num = esp_ble_get_bond_device_num();
    if (dev_num > 0) {
        esp_ble_bond_dev_t* list = (esp_ble_bond_dev_t*) malloc(sizeof(esp_ble_bond_dev_t) * dev_num);
        if (list != nullptr) {
            esp_ble_get_bond_device_list(&dev_num, list);
            for (int i = 0; i < dev_num; i++) {
                esp_ble_remove_bond_device((list + i)->bd_addr);
            }
            free(list);
        }
    }
    for (int i = 0; i < MAX_BLE_CONNS; i++) {
        if (ble_slots[i].active && ble_slots[i].hid_dev != nullptr) {
            esp_hidh_dev_close(ble_slots[i].hid_dev);
        }
    }
    bonds_changed_pending = true;
}

void get_bonded_device_info(uint32_t index, bonded_device_response_t* out) {
    memset(out, 0, sizeof(bonded_device_response_t));
    out->index = index;
    int dev_num = esp_ble_get_bond_device_num();
    out->total_count = (uint8_t) dev_num;
    if ((int) index >= dev_num || dev_num <= 0) return;
    esp_ble_bond_dev_t* list = (esp_ble_bond_dev_t*) malloc(sizeof(esp_ble_bond_dev_t) * dev_num);
    if (list != nullptr) {
        esp_ble_get_bond_device_list(&dev_num, list);
        out->addr_type = (list + index)->bd_addr_type;
        for (int b = 0; b < 6; b++) {
            out->addr[b] = (list + index)->bd_addr[5 - b];
        }
        for (int s = 0; s < MAX_BLE_CONNS; s++) {
            if (ble_slots[s].active && memcmp(ble_slots[s].bda, (list + index)->bd_addr, 6) == 0) {
                out->is_connected = 1;
                break;
            }
        }
        free(list);
    }
}

void unpair_single_device(uint8_t addr_type, const uint8_t addr[6]) {
    (void) addr_type;
    esp_bd_addr_t bda;
    for (int b = 0; b < 6; b++) {
        bda[b] = addr[5 - b];
    }
    for (int s = 0; s < MAX_BLE_CONNS; s++) {
        if (ble_slots[s].active && memcmp(ble_slots[s].bda, bda, 6) == 0 && ble_slots[s].hid_dev != nullptr) {
            esp_hidh_dev_close(ble_slots[s].hid_dev);
        }
    }
    esp_ble_remove_bond_device(bda);
    bonds_changed_pending = true;
}

static int find_or_alloc_slot(const esp_bd_addr_t bda) {
    int free_idx = -1;
    for (int i = 0; i < MAX_BLE_CONNS; i++) {
        if (ble_slots[i].active && memcmp(ble_slots[i].bda, bda, 6) == 0) return i;
        if (!ble_slots[i].active && free_idx < 0) free_idx = i;
    }
    return free_idx;
}

static void hidh_callback(void* handler_args, esp_event_base_t base, int32_t id, void* event_data) {
    (void) handler_args; (void) base;
    esp_hidh_event_t event = (esp_hidh_event_t) id;
    esp_hidh_event_data_t* param = (esp_hidh_event_data_t*) event_data;

    switch (event) {
        case ESP_HIDH_OPEN_EVENT: {
            if (param->open.status == ESP_OK) {
                snprintf(last_ble_note, sizeof(last_ble_note), "Connected!");
                const uint8_t* bda = esp_hidh_dev_bda_get(param->open.dev);
                int slot = find_or_alloc_slot(bda);
                if (slot >= 0) {
                    ble_slots[slot].active = true;
                    memcpy(ble_slots[slot].bda, bda, 6);
                    ble_slots[slot].hid_dev = param->open.dev;

                    size_t num_maps = 0;
                    esp_hid_raw_report_map_t* maps = nullptr;
                    esp_hidh_dev_report_maps_get(param->open.dev, &num_maps, &maps);

                    static queued_descriptor_t desc;
                    desc.interface = (uint16_t) (slot << 8);
                    desc.hub_port = 0;
                    desc.vid = esp_hidh_dev_vendor_id_get(param->open.dev);
                    desc.pid = esp_hidh_dev_product_id_get(param->open.dev);
                    desc.size = 0;
                    if (maps != nullptr && num_maps > 0 && maps->data != nullptr && maps->len > 0) {
                        desc.size = (maps->len > sizeof(desc.data)) ? sizeof(desc.data) : maps->len;
                        memcpy(desc.data, maps->data, desc.size);
                    }
                    last_desc_size = desc.size;
                    xQueueSend(descriptor_q, &desc, 0);
                    bonds_changed_pending = true;
                }
            } else {
                snprintf(last_ble_note, sizeof(last_ble_note), "Err:0x%X", param->open.status);
            }
            peers_only = true;
            request_ble_scan(0);
            break;
        }
        case ESP_HIDH_INPUT_EVENT: {
            const uint8_t* bda = esp_hidh_dev_bda_get(param->input.dev);
            int slot = find_or_alloc_slot(bda);
            if (slot >= 0 && ble_slots[slot].active) {
                static queued_report_t rep;
                rep.interface = (uint16_t) (slot << 8);
                rep.report_id = param->input.report_id;
                rep.len = (param->input.length > sizeof(rep.data)) ? sizeof(rep.data) : param->input.length;
                memcpy(rep.data, param->input.data, rep.len);
                rx_packet_count++;
                xQueueSend(report_q, &rep, 0);
            }
            break;
        }
        case ESP_HIDH_CLOSE_EVENT: {
            const uint8_t* bda = esp_hidh_dev_bda_get(param->close.dev);
            for (int i = 0; i < MAX_BLE_CONNS; i++) {
                if (ble_slots[i].active && memcmp(ble_slots[i].bda, bda, 6) == 0) {
                    ble_slots[i].active = false;
                    ble_slots[i].hid_dev = nullptr;
                    uint16_t iface = (uint16_t) (i << 8);
                    xQueueSend(disconnected_q, &iface, 0);
                    bonds_changed_pending = true;
                    break;
                }
            }
            peers_only = true;
            request_ble_scan(0);
            break;
        }
        default:
            break;
    }
}

static bool check_ltv_is_hid(const uint8_t* buf, uint8_t len) {
    uint8_t pos = 0;
    while (pos + 1 < len) {
        uint8_t field_len = *(buf + pos);
        if (field_len == 0 || pos + field_len >= len) break;
        uint8_t ad_type = *(buf + pos + 1);
        const uint8_t* val = buf + pos + 2;
        uint8_t val_len = field_len - 1;

        // 0x02 = 16-bit Service UUIDs (Incomplete), 0x03 = 16-bit Service UUIDs (Complete)
        if ((ad_type == 0x02 || ad_type == 0x03) && val_len >= 2) {
            for (uint8_t i = 0; i + 1 < val_len; i += 2) {
                uint16_t uuid16 = *(val + i) | (*(val + i + 1) << 8);
                if (uuid16 == 0x1812) return true; // HID Service UUID
            }
        }
        // 0x19 = Appearance (0x03C0..0x03FF = HID Keyboard/Mouse/Joystick/Gamepad)
        if (ad_type == 0x19 && val_len >= 2) {
            uint16_t appearance = *(val + 0) | (*(val + 1) << 8);
            if ((appearance & 0xFFC0) == 0x03C0) return true;
        }
        pos += field_len + 1;
    }
    return false;
}

static bool adv_is_hid_device(const uint8_t* ble_adv, uint8_t adv_len, uint8_t scan_rsp_len) {
    if (check_ltv_is_hid(ble_adv, adv_len)) return true;
    if (scan_rsp_len > 0 && check_ltv_is_hid(ble_adv + adv_len, scan_rsp_len)) return true;
    return false;
}

static SemaphoreHandle_t ble_connect_sem;

static void ble_connect_task(void* arg) {
    (void) arg;
    while (true) {
        if (xSemaphoreTake(ble_connect_sem, portMAX_DELAY) == pdTRUE) {
            snprintf(last_ble_note, sizeof(last_ble_note), "Connecting...");
            esp_hidh_dev_t* dev = esp_hidh_dev_open(
                pending_connect_bda,
                ESP_HID_TRANSPORT_BLE,
                pending_connect_addr_type);
            if (dev == nullptr) {
                snprintf(last_ble_note, sizeof(last_ble_note), "Open failed");
                peers_only = true;
                request_ble_scan(0);
            }
        }
    }
}

static bool deferred_gattc_open = false;
static esp_gatt_if_t saved_gattc_if;
static esp_ble_gattc_cb_param_t saved_gattc_open_param;

static void gap_callback(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* param) {
    switch (event) {
        case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
            scanning = true;
            esp_ble_gap_start_scanning(pending_scan_duration);
            break;
        case ESP_GAP_BLE_SCAN_STOP_COMPLETE_EVT:
           scanning = false;
           if (pending_connect) {
               pending_connect = false;
               xSemaphoreGive(ble_connect_sem);
           } else {
               scanning = true;
               esp_ble_gap_start_scanning(pending_scan_duration);
           }
           break;
        case ESP_GAP_BLE_SCAN_RESULT_EVT: {
            if (param->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT) {
                bool is_bonded = false;
                int dev_num = esp_ble_get_bond_device_num();
                if (dev_num > 0) {
                    esp_ble_bond_dev_t* list = (esp_ble_bond_dev_t*) malloc(sizeof(esp_ble_bond_dev_t) * dev_num);
                    if (list != nullptr) {
                        esp_ble_get_bond_device_list(&dev_num, list);
                        for (int i = 0; i < dev_num; i++) {
                            if (memcmp((list + i)->bd_addr, param->scan_rst.bda, 6) == 0) {
                                is_bonded = true;
                                break;
                            }
                        }
                        free(list);
                    }
                }
                uint8_t total_adv_len = param->scan_rst.adv_data_len + param->scan_rst.scan_rsp_len;

	             scan_adv_count++;
	             bool has_hids = adv_is_hid_device(
	                 param->scan_rst.ble_adv,
	                 param->scan_rst.adv_data_len,
	                 param->scan_rst.scan_rsp_len);
	             if (has_hids) {
	                 scan_hid_count++;
	             }
	
	             if (!pending_connect && (is_bonded || (!peers_only && has_hids))) {
	                 snprintf(last_ble_note, sizeof(last_ble_note), "Opening HID...");
	                 memcpy(pending_connect_bda, param->scan_rst.bda, 6);
	                 pending_connect_addr_type = param->scan_rst.ble_addr_type;
	                 pending_connect = true;
	                 esp_ble_gap_stop_scanning();
	             }
            } else if (param->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_CMPL_EVT) {
                scanning = false;
                if (!peers_only) {
                    peers_only = true;
                    pending_scan_duration = 0;
                    scanning = true;
                    esp_ble_gap_start_scanning(0);
                }
            }
            break;
        }
        case ESP_GAP_BLE_SEC_REQ_EVT:
            esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, true);
            break;
        case ESP_GAP_BLE_AUTH_CMPL_EVT:
            if (param->ble_security.auth_cmpl.success) {
                bonds_changed_pending = true;
                if (deferred_gattc_open) {
                    deferred_gattc_open = false;
                    esp_hidh_gattc_event_handler(ESP_GATTC_OPEN_EVT, saved_gattc_if, &saved_gattc_open_param);
                }
            } else {
                snprintf(last_ble_note, sizeof(last_ble_note), "AuthErr:0x%X", param->ble_security.auth_cmpl.fail_reason);
                if (deferred_gattc_open) {
                    deferred_gattc_open = false;
                    esp_hidh_gattc_event_handler(ESP_GATTC_OPEN_EVT, saved_gattc_if, &saved_gattc_open_param);
                }
            }
            break;
         case ESP_GAP_BLE_AUTH_CMPL_EVT:
            if (param->ble_security.auth_cmpl.success) {
                bonds_changed_pending = true;
                if (deferred_gattc_open) {
                    deferred_gattc_open = false;
                    esp_hidh_gattc_event_handler(ESP_GATTC_OPEN_EVT, saved_gattc_if, &saved_gattc_open_param);
                }
                if (fresh_pairing) {
                    fresh_pairing = false;
                    // Re-open once bonded so CCCD notifications & report map initialize cleanly
                    for (int i = 0; i < MAX_BLE_CONNS; i++) {
                        if (ble_slots[i].active && memcmp(ble_slots[i].bda, param->ble_security.auth_cmpl.bd_addr, 6) == 0 && ble_slots[i].hid_dev != nullptr) {
                            esp_hidh_dev_close(ble_slots[i].hid_dev);
                            break;
                        }
                    }
                }
            } else {
                fresh_pairing = false;
                snprintf(last_ble_note, sizeof(last_ble_note), "AuthErr:0x%X", param->ble_security.auth_cmpl.fail_reason);
                if (deferred_gattc_open) {
                    deferred_gattc_open = false;
                    esp_hidh_gattc_event_handler(ESP_GATTC_OPEN_EVT, saved_gattc_if, &saved_gattc_open_param);
                }
            }
            break;
        default:
            break;
    }
}
enum { ITF_NUM_HID_OUT = 0, ITF_NUM_HID_CFG = 1, ITF_NUM_TOTAL };
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN + TUD_HID_DESC_LEN)
#define EPNUM_HID_OUT 0x81
#define EPNUM_HID_CFG 0x82

static uint8_t desc_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 100),
    TUD_HID_DESCRIPTOR(ITF_NUM_HID_OUT, 0, HID_ITF_PROTOCOL_NONE, 0, EPNUM_HID_OUT, 64, 1),
    TUD_HID_DESCRIPTOR(ITF_NUM_HID_CFG, 0, HID_ITF_PROTOCOL_NONE, config_report_descriptor_length, EPNUM_HID_CFG, 64, 1),
};

static tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0x00, .bDeviceSubClass = 0x00, .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0xCAFE, .idProduct = 0xBAF2, .bcdDevice = 0x0100,
    .iManufacturer = 0x01, .iProduct = 0x02, .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

static char const* string_desc_arr[] = {
    (const char[]) { 0x09, 0x04 }, "Espressif", "HID Remapper Bluetooth", "ESP32S3-001",
};

extern "C" uint8_t const* tud_hid_descriptor_report_cb(uint8_t instance) {
    return (instance == 0) ? our_descriptor->descriptor : config_report_descriptor;
}

extern "C" uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t* buffer, uint16_t reqlen) {
    (void) report_type;
    if (instance == 0) return handle_get_report0(report_id, buffer, reqlen);
    if (instance == 1) {
        uint16_t ret = 0;
        xSemaphoreTake(get_report_mutex, portMAX_DELAY);
        if (get_report_response_ready) {
            ret = MIN(reqlen, CONFIG_SIZE);
            memcpy(buffer, get_report_buf, ret);
            get_report_response_ready = false;
        }
        xSemaphoreGive(get_report_mutex);
        return ret;
    }
    return 0;
}

extern "C" void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t const* buffer, uint16_t bufsize) {
    (void) report_type;
    if (instance == 0) {
        if (set_report0_synchronous(report_id)) {
            handle_set_report0(report_id, buffer, bufsize);
            return;
        }
        queued_set_report_t item = { instance, report_id, (uint16_t) MIN(bufsize, sizeof(item.data)), {} };
        memcpy(item.data, buffer, item.len);
        xQueueSend(set_report_q, &item, 0);
        return;
    }
    if (instance == 1 && report_id == REPORT_ID_CONFIG && bufsize >= CONFIG_SIZE) {
        set_feature_t* req = (set_feature_t*) buffer;
        if (req->command == ConfigCommand::PAIR_NEW_DEVICE ||
            req->command == ConfigCommand::CLEAR_BONDS ||
            req->command == ConfigCommand::UNPAIR_DEVICE) {
            queued_set_report_t item = { instance, report_id, (uint16_t) MIN(bufsize, sizeof(item.data)), {} };
            memcpy(item.data, buffer, item.len);
            xQueueSend(set_report_q, &item, 0);
        } else {
            handle_set_report1(report_id, buffer, bufsize);
            if (need_to_persist_config) {
                persist_config_return_code = persist_config();
                need_to_persist_config = false;
            }
            uint8_t tmp[64];
            uint16_t rlen = handle_get_report1(REPORT_ID_CONFIG, tmp, sizeof(tmp));
            if (rlen > 0) {
                xSemaphoreTake(get_report_mutex, portMAX_DELAY);
                get_report_response_ready = true;
                memcpy(get_report_buf, tmp, sizeof(get_report_buf));
                xSemaphoreGive(get_report_mutex);
            }
        }
    }
}

extern "C" void tud_umount_cb(void) { reset_auth_session(); }

static bool do_send_report(uint8_t interface, const uint8_t* report_with_id, uint8_t len) {
    if (!tud_hid_n_ready(interface)) return false;
    return tud_hid_n_report(interface, report_with_id[0], report_with_id + 1, len - 1);
}


static void gattc_callback(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if, esp_ble_gattc_cb_param_t* param) {
    if (event == ESP_GATTC_OPEN_EVT && param->open.status == ESP_GATT_OK) {
        snprintf(last_ble_note, sizeof(last_ble_note), "Encrypting...");
        saved_gattc_if = gattc_if;
        memcpy(&saved_gattc_open_param, param, sizeof(esp_ble_gattc_cb_param_t));
        deferred_gattc_open = true;
        esp_ble_set_encryption(param->open.remote_bda, ESP_BLE_SEC_ENCRYPT_NO_MITM);
        return; // Wait for ESP_GAP_BLE_AUTH_CMPL_EVT before starting HID GATT discovery!
    }
    esp_hidh_gattc_event_handler(event, gattc_if, param);
}


extern "C" void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    my_mutexes_init();
    lcd_init();

    report_q = xQueueCreate(128, sizeof(queued_report_t));
    descriptor_q = xQueueCreate(8, sizeof(queued_descriptor_t));
    disconnected_q = xQueueCreate(8, sizeof(uint16_t));
    set_report_q = xQueueCreate(8, sizeof(queued_set_report_t));

    load_persisted_nvs();
    our_descriptor = &our_descriptors[our_descriptor_number];
    if (our_descriptor->vid != 0 && our_descriptor->pid != 0) {
        desc_device.idVendor = our_descriptor->vid;
        desc_device.idProduct = our_descriptor->pid;
    }

    uint16_t out_desc_len = our_descriptor->descriptor_length;
    *(desc_configuration + 25) = out_desc_len & 0xFF;
    *(desc_configuration + 26) = (out_desc_len >> 8) & 0xFF;

    const tinyusb_config_t tusb_cfg = {
        .device_descriptor = &desc_device,
        .string_descriptor = string_desc_arr,
        .string_descriptor_count = sizeof(string_desc_arr) / sizeof(string_desc_arr[0]),
        .external_phy = false,
        .configuration_descriptor = desc_configuration,
    };

    uint8_t uid[8] = { 0 };
    get_unique_device_id(uid);
    snprintf(usb_serial_str, sizeof(usb_serial_str), "%02X%02X%02X%02X%02X%02X",
             uid[0], uid[1], uid[2], uid[3], uid[4], uid[5]);
    string_desc_arr[3] = usb_serial_str;

    ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));

    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT));
    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&bt_cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_BLE));
    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());

    esp_ble_auth_req_t auth_req = ESP_LE_AUTH_REQ_SC_BOND;
    esp_ble_io_cap_t iocap = ESP_IO_CAP_NONE;
    uint8_t key_size = 16;
    uint8_t init_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    uint8_t rsp_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth_req, sizeof(auth_req));
    esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &iocap, sizeof(iocap));
    esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE, &key_size, sizeof(key_size));
    esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &init_key, sizeof(init_key));
    esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &rsp_key, sizeof(rsp_key));
    esp_ble_gap_register_callback(gap_callback);


    ESP_ERROR_CHECK(esp_ble_gattc_register_callback(gattc_callback));
    esp_hidh_config_t hidh_cfg = { .callback = hidh_callback, .event_stack_size = 4096, .callback_arg = nullptr };
    ESP_ERROR_CHECK(esp_hidh_init(&hidh_cfg));
    ESP_ERROR_CHECK(esp_ble_gattc_app_register(0));

    ble_connect_sem = xSemaphoreCreateBinary();
    xTaskCreate(ble_connect_task, "ble_conn", 4096, nullptr, 5, nullptr);

    parse_our_descriptor();
    set_mapping_from_config();

    esp_ble_scan_params_t scan_params = {
        .scan_type = BLE_SCAN_TYPE_ACTIVE,
        .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
        .scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL,
        .scan_interval = 0x50,
        .scan_window = 0x30,
        .scan_duplicate = BLE_SCAN_DUPLICATE_DISABLE,
    };
    pending_scan_duration = 0;
    esp_ble_gap_set_scan_params(&scan_params);

    queued_report_t in_rep;
    queued_descriptor_t in_desc;
    uint16_t disc_iface;
    queued_set_report_t set_rep;
    uint64_t last_tick_us = get_time();

    while (true) {
        while (xQueueReceive(descriptor_q, &in_desc, 0) == pdTRUE) {
            parse_descriptor(in_desc.vid, in_desc.pid, in_desc.data, in_desc.size, in_desc.interface, in_desc.hub_port);
        }

        if (their_descriptor_updated) {
            update_their_descriptor_derivates();
            their_descriptor_updated = false;
        }

        while (xQueueReceive(report_q, &in_rep, 0) == pdTRUE) {
            handle_received_report(in_rep.data, in_rep.len, in_rep.interface, in_rep.report_id);
        }

        uint64_t now = get_time();
        if (now - last_tick_us >= 1000) {
            last_tick_us = now;
            process_mapping(true);
        }

        send_report(do_send_report);

        if (bonds_changed_pending) {
            uint8_t notify_buf[2] = { REPORT_ID_BONDS_CHANGED, 1 };
            if (do_send_report(1, notify_buf, sizeof(notify_buf))) {
                bonds_changed_pending = false;
            }
        } else {
            send_monitor_report(do_send_report);
        }

        while (xQueueReceive(set_report_q, &set_rep, 0) == pdTRUE) {
            if (set_rep.interface == 0) {
                handle_set_report0(set_rep.report_id, set_rep.data, set_rep.len);
            } else if (set_rep.interface == 1) {
                handle_set_report1(set_rep.report_id, set_rep.data, set_rep.len);
            }
        }

        while (xQueueReceive(disconnected_q, &disc_iface, 0) == pdTRUE) {
            device_disconnected_callback(disc_iface);
        }


        if (config_updated) {
            set_mapping_from_config();
            config_updated = false;
        }

        int conn_count = 0;
        for (int i = 0; i < MAX_BLE_CONNS; i++) {
            if (ble_slots[i].active) conn_count++;
        }
        lcd_show_status(!peers_only, conn_count, scan_adv_count, scan_hid_count, last_ble_note, last_desc_size, rx_packet_count);

        taskYIELD();

    }
}
