#include <cstdio>
#include <cstring>

#include <bsp/board_api.h>
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/uart.h"
#include "pico/platform.h"
#include "pico/stdlib.h"
#include "pico/time.h"

#include "pio_usb.h"
#include "tusb.h"
#include "uart_bridge.h"

#define BRIDGE_UART uart0
#define UART_TX_PIN 0 // GP0 -> nice!nano RX (P0.08)
#define UART_RX_PIN 1 // GP1 <- nice!nano TX (P0.06)

#ifndef PICO_DEFAULT_PIO_USB_DP_PIN
#define PICO_DEFAULT_PIO_USB_DP_PIN 2
#endif
#ifndef PICO_DEFAULT_PIO_USB_DP_PIN2
#define PICO_DEFAULT_PIO_USB_DP_PIN2 4
#endif
#ifndef PICO_DEFAULT_PIO_USB_DP_PIN3
#define PICO_DEFAULT_PIO_USB_DP_PIN3 6
#endif

#define USB_PORT1_DP PICO_DEFAULT_PIO_USB_DP_PIN
#define USB_PORT2_DP PICO_DEFAULT_PIO_USB_DP_PIN2
#define USB_PORT3_DP PICO_DEFAULT_PIO_USB_DP_PIN3

#ifdef BRIDGE_RP2040_ZERO

#include "hardware/clocks.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "pico/platform.h"

#define WS2812_PIN 16

static uint32_t ws_c0h, ws_c0l, ws_c1h, ws_c1l;
static uint32_t led_off_time_ms = 0;
static bool led_is_on = false;

static void ws2812_set_rgb(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t grb = ((uint32_t) g << 16) | ((uint32_t) r << 8) | (uint32_t) b;
    const uint32_t mask = 1u << WS2812_PIN;

    uint32_t irq = save_and_disable_interrupts();
    for (int i = 23; i >= 0; i--) {
        if ((grb >> i) & 1u) {
            sio_hw->gpio_set = mask;
            busy_wait_at_least_cycles(ws_c1h);
            sio_hw->gpio_clr = mask;
            busy_wait_at_least_cycles(ws_c1l);
        } else {
            sio_hw->gpio_set = mask;
            busy_wait_at_least_cycles(ws_c0h);
            sio_hw->gpio_clr = mask;
            busy_wait_at_least_cycles(ws_c0l);
        }
    }
    restore_interrupts(irq);
    busy_wait_us_32(60);
}

static void led_init() {
    uint32_t mhz = clock_get_hz(clk_sys) / 1000000;
    ws_c0h = (mhz * 35) / 100;
    ws_c0l = (mhz * 85) / 100;
    ws_c1h = (mhz * 75) / 100;
    ws_c1l = (mhz * 45) / 100;

    gpio_init(WS2812_PIN);
    gpio_set_dir(WS2812_PIN, GPIO_OUT);
    gpio_put(WS2812_PIN, 0);
    busy_wait_us_32(60);

    for (int i = 0; i < 3; i++) {
        ws2812_set_rgb(0, 0, 24);
        sleep_ms(80);
        ws2812_set_rgb(0, 0, 0);
        sleep_ms(80);
    }
}

static void led_pulse(uint32_t duration_ms) {
    if (duration_ms < 100) {
        return; // Ignore 20 ms HID report / UART traffic flashes
    }
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (led_is_on && (int32_t)(led_off_time_ms - (now + duration_ms)) > 0) {
        return;
    }
    ws2812_set_rgb(0, 20, 24); // Cyan for connect/disconnect only
    led_is_on = true;
    led_off_time_ms = now + duration_ms;
}

static void led_update() {
    if (led_is_on) {
        uint32_t now = to_ms_since_boot(get_absolute_time());
        if ((int32_t)(now - led_off_time_ms) >= 0) {
            ws2812_set_rgb(0, 0, 0);
            led_is_on = false;
        }
    }
}

#elif defined(BRIDGE_XIAO_RP2040)

#define BRIDGE_LED_PIN 17 // Red user LED (active-low; use 25 for Blue, 16 for Green)

static volatile uint64_t led_off_at_us = 0;

static void led_pulse(uint32_t duration_ms) {
    if (duration_ms < 100) {
        return; // Ignore 20 ms HID traffic flashes
    }
    gpio_put(BRIDGE_LED_PIN, 0); // Active-low ON
    uint64_t target = time_us_64() + (uint64_t)duration_ms * 1000ULL;
    if (target > led_off_at_us) {
        led_off_at_us = target;
    }
}

static void led_update() {
    if (led_off_at_us != 0 && time_us_64() >= led_off_at_us) {
        gpio_put(BRIDGE_LED_PIN, 1); // Active-low OFF
        led_off_at_us = 0;
    }
}

static void led_init() {
    gpio_init(BRIDGE_LED_PIN);
    gpio_set_dir(BRIDGE_LED_PIN, GPIO_OUT);
    gpio_put(BRIDGE_LED_PIN, 1); // Start OFF
    for (int i = 0; i < 3; i++) {
        gpio_put(BRIDGE_LED_PIN, 0);
        sleep_ms(80);
        gpio_put(BRIDGE_LED_PIN, 1);
        sleep_ms(80);
    }
}

#else

// Existing Pro Micro RP2040 GP17 single-color LED implementation stays untouched here
#define BRIDGE_LED_PIN 17

static volatile uint64_t led_off_at_us = 0;

static void led_pulse(uint32_t duration_ms) {
    gpio_put(BRIDGE_LED_PIN, 1);
    uint64_t target = time_us_64() + (uint64_t)duration_ms * 1000ULL;
    if (target > led_off_at_us) {
        led_off_at_us = target;
    }
}

static void led_update() {
    if (led_off_at_us != 0 && time_us_64() >= led_off_at_us) {
        gpio_put(BRIDGE_LED_PIN, 0);
        led_off_at_us = 0;
    }
}

static void led_init() {
    gpio_init(BRIDGE_LED_PIN);
    gpio_set_dir(BRIDGE_LED_PIN, GPIO_OUT);
    for (int i = 0; i < 3; i++) {
        gpio_put(BRIDGE_LED_PIN, 1);
        sleep_ms(60);
        gpio_put(BRIDGE_LED_PIN, 0);
        sleep_ms(60);
    }
}

#endif


// Offset interface IDs by 0x1000 so they never collide with nRF52840 BLE conn_idx << 8 (0x0000..0x0700)
static inline uint16_t make_interface_id(uint8_t dev_addr, uint8_t instance) {
    return (uint16_t)(0x1000 | ((dev_addr & 0x0F) << 4) | (instance & 0x0F));
}

static void uart_send_frame(BridgeMsgType type, const uint8_t* payload, uint16_t len) {
    bridge_header_t hdr = {
        .magic0 = UART_BRIDGE_MAGIC0,
        .magic1 = UART_BRIDGE_MAGIC1,
        .type = type,
        .len = len,
    };
    uint8_t crc = bridge_crc8((const uint8_t*)&hdr.type, sizeof(hdr.type) + sizeof(hdr.len));
    for (uint16_t i = 0; i < len; i++) {
        crc ^= *(payload + i);
        for (uint8_t b = 0; b < 8; b++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
        }
    }
    uart_write_blocking(BRIDGE_UART, (const uint8_t*)&hdr, sizeof(hdr));
    if (len > 0) {
        uart_write_blocking(BRIDGE_UART, payload, len);
    }
    uart_write_blocking(BRIDGE_UART, &crc, 1);
}

// Cache active device descriptors so nice!nano can request a replay on boot/reconnect
struct cached_dev_t {
    bool active;
    uint16_t iface;
    uint16_t frame_len;
    uint8_t frame_buf[7 + 512];
};

#define MAX_CACHED_DEVS 16
static cached_dev_t cached_devs[MAX_CACHED_DEVS];

static void send_cached_dev(const cached_dev_t& dev) {
    uart_send_frame(BridgeMsgType::DEV_CONNECTED, dev.frame_buf, dev.frame_len);
}

// 1 ms SOF timer required by Pico-PIO-USB when skip_alarm_pool = true
static bool __no_inline_not_in_flash_func(manual_sof)(repeating_timer_t* rt) {
    (void)rt;
    pio_usb_host_frame();
    return true;
}

static repeating_timer_t sof_timer;

// TinyUSB Host Callbacks
extern "C" void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance, uint8_t const* desc_report, uint16_t desc_len) {
    led_pulse(150);

    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(dev_addr, &vid, &pid);

    tuh_bus_info_t bus_info;
    tuh_bus_info_get(dev_addr, &bus_info);
    uint8_t hub_port = (bus_info.hub_addr == 0) ? bus_info.rhport : bus_info.hub_port;

    uint16_t iface = make_interface_id(dev_addr, instance);
    uint16_t copy_len = (desc_len > 512) ? 512 : desc_len;

    cached_dev_t* slot = nullptr;
    for (int i = 0; i < MAX_CACHED_DEVS; i++) {
        if ((cached_devs + i)->active && (cached_devs + i)->iface == iface) {
            slot = cached_devs + i;
            break;
        }
        if (!(cached_devs + i)->active && slot == nullptr) {
            slot = cached_devs + i;
        }
    }

    if (slot != nullptr) {
        slot->active = true;
        slot->iface = iface;
        slot->frame_len = 7 + copy_len;
        memcpy(slot->frame_buf + 0, &iface, 2);
        memcpy(slot->frame_buf + 2, &vid, 2);
        memcpy(slot->frame_buf + 4, &pid, 2);
        *(slot->frame_buf + 6) = hub_port;
        memcpy(slot->frame_buf + 7, desc_report, copy_len);
        send_cached_dev(*slot);
    }

    tuh_hid_receive_report(dev_addr, instance);
}

extern "C" void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance) {
    led_pulse(150);

    uint16_t iface = make_interface_id(dev_addr, instance);
    for (int i = 0; i < MAX_CACHED_DEVS; i++) {
        if ((cached_devs + i)->active && (cached_devs + i)->iface == iface) {
            (cached_devs + i)->active = false;
            break;
        }
    }
    uart_send_frame(BridgeMsgType::DEV_DISCONNECTED, (const uint8_t*)&iface, sizeof(iface));
}

extern "C" void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance, uint8_t const* report, uint16_t len) {
    led_pulse(20);

    uint16_t iface = make_interface_id(dev_addr, instance);

    static uint8_t msg_buf[3 + 64];
    uint16_t copy_len = (len > 64) ? 64 : len;
    memcpy(msg_buf + 0, &iface, 2);
    *(msg_buf + 2) = 0; // TinyUSB includes report_id inside report when report IDs are used
    memcpy(msg_buf + 3, report, copy_len);

    uart_send_frame(BridgeMsgType::INPUT_REPORT, msg_buf, 3 + copy_len);

    tuh_hid_receive_report(dev_addr, instance);
}

// Parse incoming SYNC_DEVICES / OUT_REPORT / SET_FEATURE frames from nice!nano
static void poll_uart_rx() {
    enum class RxState { MAGIC0, MAGIC1, TYPE, LEN0, LEN1, PAYLOAD, CRC };
    static RxState state = RxState::MAGIC0;
    static BridgeMsgType msg_type;
    static uint16_t payload_len = 0;
    static uint16_t payload_pos = 0;
    static uint8_t payload[128];

    while (uart_is_readable(BRIDGE_UART)) {
        uint8_t b = uart_getc(BRIDGE_UART);
        switch (state) {
            case RxState::MAGIC0:
                if (b == UART_BRIDGE_MAGIC0) state = RxState::MAGIC1;
                break;
            case RxState::MAGIC1:
                state = (b == UART_BRIDGE_MAGIC1) ? RxState::TYPE : RxState::MAGIC0;
                break;
            case RxState::TYPE:
                msg_type = (BridgeMsgType)b;
                state = RxState::LEN0;
                break;
            case RxState::LEN0:
                payload_len = b;
                state = RxState::LEN1;
                break;
            case RxState::LEN1:
                payload_len |= ((uint16_t)b << 8);
                payload_pos = 0;
                if (payload_len > sizeof(payload)) {
                    state = RxState::MAGIC0;
                } else {
                    state = (payload_len > 0) ? RxState::PAYLOAD : RxState::CRC;
                }
                break;
            case RxState::PAYLOAD:
                *(payload + payload_pos++) = b;
                if (payload_pos >= payload_len) state = RxState::CRC;
                break;
            case RxState::CRC: {
                uint8_t hdr_bytes[3] = { (uint8_t)msg_type, (uint8_t)(payload_len & 0xFF), (uint8_t)(payload_len >> 8) };
                uint8_t crc = bridge_crc8(hdr_bytes, 3);
                for (uint16_t i = 0; i < payload_len; i++) {
                    crc ^= *(payload + i);
                    for (uint8_t bit = 0; bit < 8; bit++) {
                        crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
                    }
                }
                if (crc == b) {
                    if (msg_type == BridgeMsgType::SYNC_DEVICES) {
                        for (int i = 0; i < MAX_CACHED_DEVS; i++) {
                            if ((cached_devs + i)->active) {
                                send_cached_dev(*(cached_devs + i));
                            }
                        }
                    } else if (payload_len >= 3) {
                        led_pulse(20);
                        uint16_t iface;
                        memcpy(&iface, payload + 0, 2);
                        uint8_t dev_addr = (iface >> 4) & 0x0F;
                        uint8_t instance = iface & 0x0F;
                        uint8_t report_id = *(payload + 2);
                        if (msg_type == BridgeMsgType::OUT_REPORT) {
                            tuh_hid_send_report(dev_addr, instance, report_id, payload + 3, payload_len - 3);
                        } else if (msg_type == BridgeMsgType::SET_FEATURE) {
                            tuh_hid_set_report(dev_addr, instance, report_id, HID_REPORT_TYPE_FEATURE, payload + 3, payload_len - 3);
                        }
                    }
                }
                state = RxState::MAGIC0;
                break;
            }
        }
    }
}

int main() {
    led_init();
    board_init();

    uart_init(BRIDGE_UART, UART_BRIDGE_BAUD);
    gpio_set_function(UART_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(UART_RX_PIN, GPIO_FUNC_UART);
    uart_set_format(BRIDGE_UART, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(BRIDGE_UART, true);

    pio_usb_configuration_t pio_cfg = PIO_USB_DEFAULT_CONFIG;
    pio_cfg.pin_dp = USB_PORT1_DP;
    pio_cfg.skip_alarm_pool = true;
    tuh_configure(1, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &pio_cfg);
    add_repeating_timer_us(-1000, manual_sof, NULL, &sof_timer);

    tusb_init();

    // Register Port 2 (GP4/GP5) and Port 3 (GP6/GP7) as additional root host ports
    pio_usb_host_add_port(USB_PORT2_DP, PIO_USB_PINOUT_DPDM);
    pio_usb_host_add_port(USB_PORT3_DP, PIO_USB_PINOUT_DPDM);

    while (true) {
        tuh_task();
        poll_uart_rx();
        led_update();
    }
}
