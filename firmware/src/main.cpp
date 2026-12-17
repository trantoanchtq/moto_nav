#include <Arduino.h>
#include <NimBLEDevice.h>
#include <atomic>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <esp_idf_version.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "board_config.h"
#include "moto_nav_engine.hpp"

using namespace motonav;

// UUIDs for MotoNav v2.1 BLE GATT Service
static constexpr const char* kServiceUuid = "6e5a0001-7b4e-4f2c-9d1e-56494c494e45";
static constexpr const char* kRxCharUuid  = "6e5a0002-7b4e-4f2c-9d1e-56494c494e45"; // Phone -> ESP (WriteNoResp)
static constexpr const char* kTxCharUuid  = "6e5a0003-7b4e-4f2c-9d1e-56494c494e45"; // ESP -> Phone (Notify)

// Single-owner static engine in .bss (zero heap allocation after boot)
static MotoNavEngine g_engine;
static uint16_t* g_band_buf[2] = {nullptr, nullptr};
static esp_lcd_panel_handle_t g_panel = nullptr;
static esp_lcd_panel_io_handle_t g_panel_io = nullptr;
static SemaphoreHandle_t g_dma_done_sem = nullptr;
static NimBLECharacteristic* g_tx_char = nullptr;
static std::atomic<bool> g_ble_connected{false};
static std::atomic<bool> g_ble_evt_connected{false};
static std::atomic<bool> g_ble_evt_subscribed{false};
static std::atomic<bool> g_ble_evt_disconnected{false};
static std::atomic<uint16_t> g_ble_peer_mtu{23u};
static bool g_usb_mirror_active = false;
static bool g_ble_slow_adv_applied = false;
static uint32_t g_adv_start_ms = 0u;
static uint32_t g_frame_idx = 0u;
static uint32_t g_last_stat_ms = 0u;
static int64_t g_last_render_us = 0;
static int64_t g_boot_bench_us = 0;
static uint8_t g_last_brightness = 255u;

struct DebouncedButton {
    int pin;
    bool stable_pressed;
    bool raw_pressed;
    uint32_t raw_change_ms;
    uint32_t press_start_ms;
    bool hold_handled;
    uint8_t click_count;
    uint32_t last_release_ms;
};

static DebouncedButton g_btn_user{PIN_BTN_USER, false, false, 0u, 0u, false, 0u, 0u};
static DebouncedButton g_btn_zin{PIN_BTN_ZOOM_IN, false, false, 0u, 0u, false, 0u, 0u};
static DebouncedButton g_btn_zout{PIN_BTN_ZOOM_OUT, false, false, 0u, 0u, false, 0u, 0u};

static void poll_one_button(DebouncedButton& b, uint32_t now_ms,
                            bool allow_multiclick,
                            void (*on_click)(uint8_t clicks),
                            void (*on_hold)(uint32_t held_ms)) {
    if (b.pin < 0) return;
    const bool raw = (digitalRead(b.pin) == LOW);
    if (raw != b.raw_pressed) {
        b.raw_pressed = raw;
        b.raw_change_ms = now_ms;
    }
    if ((now_ms - b.raw_change_ms) >= 25u && raw != b.stable_pressed) {
        b.stable_pressed = raw;
        if (raw) {
            b.press_start_ms = now_ms;
            b.hold_handled = false;
        } else {
            if (!b.hold_handled) {
                if (allow_multiclick) {
                    ++b.click_count;
                    b.last_release_ms = now_ms;
                } else if (on_click) {
                    on_click(1u);
                }
            }
        }
    }
    if (b.stable_pressed && !b.hold_handled && (now_ms - b.press_start_ms >= 850u)) {
        b.hold_handled = true;
        b.click_count = 0u;
        if (on_hold) on_hold(now_ms - b.press_start_ms);
    }
    if (allow_multiclick && !b.stable_pressed && b.click_count > 0u &&
        (now_ms - b.last_release_ms >= 340u)) {
        const uint8_t c = b.click_count;
        b.click_count = 0u;
        if (on_click) on_click(c);
    }
}

static void poll_hardware_buttons(uint32_t now_ms) {
    const bool has_dedicated_zoom = (PIN_BTN_ZOOM_IN >= 0 && PIN_BTN_ZOOM_OUT >= 0);
    poll_one_button(
        g_btn_zin, now_ms, false,
        [](uint8_t) { g_engine.zoom_in(); },
        [](uint32_t) { g_engine.set_auto_zoom(); }
    );
    poll_one_button(
        g_btn_zout, now_ms, false,
        [](uint8_t) { g_engine.zoom_out(); },
        [](uint32_t) { g_engine.toggle_north_up(); }
    );
    if (has_dedicated_zoom) {
        poll_one_button(
            g_btn_user, now_ms, false,
            [](uint8_t) { g_engine.cycle_screen_mode(); },
            [](uint32_t) { g_engine.toggle_theme(); }
        );
    } else {
        // Single-button C3: 1x=Zoom In, 2x=Zoom Out, 3x=Auto Zoom, Hold>=850ms=Theme/Mode
        poll_one_button(
            g_btn_user, now_ms, true,
            [](uint8_t clicks) {
                if (clicks == 1u) g_engine.zoom_in();
                else if (clicks == 2u) g_engine.zoom_out();
                else g_engine.set_auto_zoom();
            },
            [](uint32_t) { g_engine.toggle_theme(); }
        );
    }
}

static bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t,
                                          esp_lcd_panel_io_event_data_t*,
                                          void* user_ctx) {
    BaseType_t woken = pdFALSE;
    auto sem = static_cast<SemaphoreHandle_t>(user_ctx);
    if (sem) {
        xSemaphoreGiveFromISR(sem, &woken);
    }
    return woken == pdTRUE;
}

class MotoServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* srv, ble_gap_conn_desc* desc) override {
        srv->updateConnParams(desc->conn_handle, 12, 24, 0, 400);
        g_ble_peer_mtu.store(srv->getPeerMTU(desc->conn_handle));
        g_ble_connected.store(true);
        g_ble_evt_connected.store(true);
    }
    void onDisconnect(NimBLEServer*) override {
        g_ble_connected.store(false);
        g_ble_evt_disconnected.store(true);
    }
    void onMTUChange(uint16_t MTU, ble_gap_conn_desc*) override {
        g_ble_peer_mtu.store(MTU);
    }
};

class MotoTxCallbacks : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic*, ble_gap_conn_desc* desc, uint16_t subValue) override {
        if (subValue > 0u) {
            NimBLEServer* srv = NimBLEDevice::getServer();
            if (srv && desc) {
                g_ble_peer_mtu.store(srv->getPeerMTU(desc->conn_handle));
            }
            g_ble_evt_subscribed.store(true);
        }
    }
};

class MotoRxCallbacks : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* chr) override {
        // Single-owner discipline: BLE callback ONLY copies raw bytes into SPSC 8 KiB ring!
        const std::string& v = chr->getValue();
        if (!v.empty()) {
            g_engine.ingest_rx_bytes(reinterpret_cast<const uint8_t*>(v.data()), v.size());
        }
    }
};

static void init_display_driver() {
    g_dma_done_sem = xSemaphoreCreateBinary();
    if (!g_dma_done_sem) return;
    xSemaphoreGive(g_dma_done_sem);

    const size_t band_bytes = static_cast<size_t>(MOTO_SCREEN_W) * MOTO_BAND_H * sizeof(uint16_t);
    for (int i = 0; i < 2; ++i) {
        g_band_buf[i] = static_cast<uint16_t*>(
            heap_caps_malloc(band_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)
        );
    }

#ifdef MOTO_NO_LCD_BENCH
    Serial.println("[LCD] MOTO_NO_LCD_BENCH active: keeping 30.7 KiB DMA buffers, skipping SPI/GPIO pins");
    return;
#else
    spi_bus_config_t buscfg = {};
    buscfg.sclk_io_num = PIN_LCD_SCK;
    buscfg.mosi_io_num = PIN_LCD_MOSI;
    buscfg.miso_io_num = -1;
    buscfg.quadwp_io_num = -1;
    buscfg.quadhd_io_num = -1;
    buscfg.max_transfer_sz = static_cast<int>(band_bytes + 64u);

    esp_err_t err = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        Serial.printf("[LCD] spi_bus_initialize skipped/err=%d (OK in no-panel bench)\n", err);
        return;
    }

    esp_lcd_panel_io_spi_config_t io_cfg = {};
    io_cfg.dc_gpio_num = PIN_LCD_DC;
    io_cfg.cs_gpio_num = PIN_LCD_CS;
    io_cfg.pclk_hz = LCD_SPI_HZ;
    io_cfg.lcd_cmd_bits = 8;
    io_cfg.lcd_param_bits = 8;
    io_cfg.spi_mode = 0;
    io_cfg.trans_queue_depth = 4;
    io_cfg.on_color_trans_done = on_color_trans_done;
    io_cfg.user_ctx = g_dma_done_sem;

    err = esp_lcd_new_panel_io_spi(reinterpret_cast<esp_lcd_spi_bus_handle_t>(SPI2_HOST), &io_cfg, &g_panel_io);
    if (err != ESP_OK) return;

    esp_lcd_panel_dev_config_t panel_cfg = {};
    panel_cfg.reset_gpio_num = PIN_LCD_RST;
    panel_cfg.bits_per_pixel = 16;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
#else
    panel_cfg.color_space = ESP_LCD_COLOR_SPACE_RGB;
#endif

    err = esp_lcd_new_panel_st7789(g_panel_io, &panel_cfg, &g_panel);
    if (err == ESP_OK && g_panel) {
        esp_lcd_panel_reset(g_panel);
        esp_lcd_panel_init(g_panel);
        esp_lcd_panel_invert_color(g_panel, LCD_INVERT_COLOR);
        esp_lcd_panel_disp_on_off(g_panel, true);
    } else {
        g_panel = nullptr;
    }
#endif
}

static void init_ble() {
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_BT);
    char dev_name[24];
    snprintf(dev_name, sizeof(dev_name), "MotoNav-%02X%02X", mac[4], mac[5]);

    NimBLEDevice::init(dev_name);
    NimBLEDevice::setMTU(247);
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);

    NimBLEServer* srv = NimBLEDevice::createServer();
    srv->setCallbacks(new MotoServerCallbacks());

    NimBLEService* svc = srv->createService(kServiceUuid);
    NimBLECharacteristic* rx_chr = svc->createCharacteristic(
        kRxCharUuid, NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE);
    rx_chr->setCallbacks(new MotoRxCallbacks());

    g_tx_char = svc->createCharacteristic(
        kTxCharUuid, NIMBLE_PROPERTY::NOTIFY | NIMBLE_PROPERTY::READ);
    g_tx_char->setCallbacks(new MotoTxCallbacks());
    svc->start();

    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    adv->addServiceUUID(kServiceUuid);
    adv->setScanResponse(true);
    // Apple recommended initial fast interval: 20ms (32 * 0.625ms)
    adv->setMinInterval(32);
    adv->setMaxInterval(48);
    adv->start();
    g_adv_start_ms = millis();
    g_ble_slow_adv_applied = false;
}

static void run_boot_benchmark() {
    // Seed a synthetic scene so bench measurement exercises full Band Renderer + Vietnamese fonts
    auto& st = g_engine.mutable_state();
    st.hello.cos_lat0_q15 = 32189u;
    st.has_hello = true;
    st.pose.x = 23756500;
    st.pose.y = 2415200;
    st.pose.heading_cdeg = 3500u;
    st.pose.speed_cmps = 972u;
    st.pose.flags = FLAG_GPS_OK | FLAG_HAS_ROUTE;
    st.has_pose = true;
    st.pose_rx_ms = millis();
    st.trip.rem_dist_m = 1450u;
    st.trip.now_min = 600u;
    st.trip.screen_mode = 1u;
    st.has_trip = true;

    const int64_t t0 = esp_timer_get_time();
    g_engine.tick_and_prepare(millis());
    int buf_idx = 0;
    for (int y = 0; y < MOTO_SCREEN_H; y += MOTO_BAND_H) {
        const int bh = (y + MOTO_BAND_H <= MOTO_SCREEN_H) ? MOTO_BAND_H : (MOTO_SCREEN_H - y);
        if (g_band_buf[buf_idx]) {
            g_engine.render_band(y, bh, g_band_buf[buf_idx], true);
        }
        buf_idx ^= 1;
    }
    const int64_t dt_us = esp_timer_get_time() - t0;
    g_boot_bench_us = dt_us;
    Serial.printf("[BENCH] %s %dx%d render_all_bands=%lld us | free_int=%u min_free=%u largest_blk=%u\n",
                  MOTO_HW_NAME, MOTO_SCREEN_W, MOTO_SCREEN_H,
                  static_cast<long long>(dt_us),
                  static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
}

static void print_stat_line() {
    uint8_t tiles_used = 0u;
    for (size_t i = 0u; i < kTileSlots; ++i) {
        if (g_engine.state().tiles[i].valid) ++tiles_used;
    }
    Serial.printf("[STAT] ble=%d mtu=%u rx_ok=%u rx_err=%u drop=%u tiles=%u/9 boot_us=%lld render_us=%lld free_int=%u min_free=%u largest=%u\n",
                  g_ble_connected.load() ? 1 : 0,
                  static_cast<unsigned>(g_ble_peer_mtu.load()),
                  static_cast<unsigned>(g_engine.rx_msgs_ok()),
                  static_cast<unsigned>(g_engine.rx_msgs_err()),
                  static_cast<unsigned>(g_engine.rx_dropped_bytes()),
                  static_cast<unsigned>(tiles_used),
                  static_cast<long long>(g_boot_bench_us),
                  static_cast<long long>(g_last_render_us),
                  static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
}

void setup() {
    Serial.begin(115200);
    pinMode(PIN_BTN_USER, INPUT_PULLUP);
    if (PIN_BTN_ZOOM_IN >= 0) pinMode(PIN_BTN_ZOOM_IN, INPUT_PULLUP);
    if (PIN_BTN_ZOOM_OUT >= 0) pinMode(PIN_BTN_ZOOM_OUT, INPUT_PULLUP);
    pinMode(PIN_ACC_SENSE, INPUT);
#ifndef MOTO_NO_LCD_BENCH
    ledcSetup(0, 5000, 8);
    ledcAttachPin(PIN_LCD_BL, 0);
    ledcWrite(0, 204); // ~80% backlight PWM
#endif

    const uint32_t epoch = esp_random();
    g_engine.init(MOTO_HW_KIND, MOTO_SCREEN_W, MOTO_SCREEN_H, MOTO_CAPS_MASK, epoch);

    init_display_driver();
    init_ble();
    run_boot_benchmark();
    // Clear synthetic benchmark scene before accepting real iPhone session
    g_engine.init(MOTO_HW_KIND, MOTO_SCREEN_W, MOTO_SCREEN_H, MOTO_CAPS_MASK, epoch);
}

void loop() {
    const uint32_t now_ms = millis();
    const uint32_t frame_start_ms = now_ms;
    poll_hardware_buttons(now_ms);

    // Handle BLE lifecycle transitions strictly in the single owner loop task
    if (g_ble_evt_disconnected.exchange(false)) {
        g_engine.reset_link();
        g_ble_slow_adv_applied = false;
        g_adv_start_ms = now_ms;
        if (!g_ble_connected.load()) {
            NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
            adv->stop();
            adv->setMinInterval(32);
            adv->setMaxInterval(48);
            NimBLEDevice::startAdvertising();
        }
    }
    if (g_ble_evt_connected.exchange(false)) {
        g_engine.reset_link();
        g_engine.queue_status();
    }
    if (g_ble_evt_subscribed.exchange(false)) {
        g_engine.queue_status();
    }

    // After 30s disconnected, step BLE advertising down from 20ms to 152.5..211.25ms
    if (!g_ble_connected.load() && !g_ble_slow_adv_applied && (now_ms - g_adv_start_ms >= 30000u)) {
        NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
        adv->stop();
        adv->setMinInterval(244); // 152.5 ms
        adv->setMaxInterval(338); // 211.25 ms
        adv->start();
        g_ble_slow_adv_applied = true;
    }

    // Host USB CDC commands: '1'=mirror on, '0'=mirror off, 'M'=toggle, 'B'=stat/bench print
    while (Serial.available() > 0) {
        const int ch = Serial.read();
        if (ch == '1') g_usb_mirror_active = true;
        else if (ch == '0') g_usb_mirror_active = false;
        else if (ch == 'M' || ch == 'm') g_usb_mirror_active = !g_usb_mirror_active;
        else if (ch == 'B' || ch == 'b') print_stat_line();
    }

    // 1. Drain SPSC RX ring into MapState & push queued STATUS/ACK notifications when subscribed
    g_engine.process_rx(now_ms);
    if (g_ble_connected.load() && g_tx_char && g_tx_char->getSubscribedCount() > 0u) {
        const uint16_t mtu = g_ble_peer_mtu.load();
        size_t max_chunk = (mtu > 23u) ? static_cast<size_t>(mtu - 3u) : 20u;
        if (max_chunk > 240u) max_chunk = 240u;
        uint8_t tx[240];
        for (int bursts = 0; bursts < 4; ++bursts) {
            const size_t n = g_engine.pop_tx_bytes(tx, max_chunk);
            if (n == 0u) break;
            g_tx_char->setValue(tx, n);
            g_tx_char->notify();
        }
    }

#ifndef MOTO_NO_LCD_BENCH
    // Apply brightness updates from phone VIEW_CFG
    const uint8_t req_br = g_engine.state().view_cfg.brightness;
    const uint8_t clamped_br = (req_br <= 100u && req_br > 0u) ? static_cast<uint8_t>((req_br * 255u) / 100u) : 204u;
    if (clamped_br != g_last_brightness) {
        ledcWrite(0, clamped_br);
        g_last_brightness = clamped_br;
    }
#endif

    // 2. Project scene once per frame & overlap CPU band N+1 with SPI DMA band N
    g_engine.tick_and_prepare(now_ms);
    ++g_frame_idx;
    const bool emit_mirror = g_usb_mirror_active && ((g_frame_idx % 6u) == 0u);
    int64_t cpu_render_us = 0;
    int buf_idx = 0;
    for (int y = 0; y < MOTO_SCREEN_H; y += MOTO_BAND_H) {
        const int bh = (y + MOTO_BAND_H <= MOTO_SCREEN_H) ? MOTO_BAND_H : (MOTO_SCREEN_H - y);
        uint16_t* px = g_band_buf[buf_idx];
        if (!px) break;

        const int64_t t_r0 = esp_timer_get_time();
        g_engine.render_band(y, bh, px, true);
        cpu_render_us += (esp_timer_get_time() - t_r0);

        if (g_panel && g_dma_done_sem) {
            if (xSemaphoreTake(g_dma_done_sem, pdMS_TO_TICKS(250)) == pdTRUE) {
                if (esp_lcd_panel_draw_bitmap(g_panel, 0, y, MOTO_SCREEN_W, y + bh, px) != ESP_OK) {
                    xSemaphoreGive(g_dma_done_sem);
                }
            }
        }

#ifdef USB_PREVIEW_MIRROR
        if (emit_mirror) {
            uint8_t hdr[8] = {
                0xAAu, 0x55u,
                static_cast<uint8_t>(y & 0xFF), static_cast<uint8_t>((y >> 8) & 0xFF),
                static_cast<uint8_t>(bh & 0xFF), static_cast<uint8_t>((bh >> 8) & 0xFF),
                static_cast<uint8_t>(MOTO_SCREEN_W & 0xFF), static_cast<uint8_t>((MOTO_SCREEN_W >> 8) & 0xFF)
            };
            Serial.write(hdr, sizeof(hdr));
            Serial.write(reinterpret_cast<const uint8_t*>(px), static_cast<size_t>(MOTO_SCREEN_W) * bh * 2u);
        }
#endif
        buf_idx ^= 1;
    }
    g_last_render_us = cpu_render_us;
    if (g_panel && g_dma_done_sem) {
        if (xSemaphoreTake(g_dma_done_sem, pdMS_TO_TICKS(250)) == pdTRUE) {
            xSemaphoreGive(g_dma_done_sem);
        }
    }

    if (!g_usb_mirror_active && (now_ms - g_last_stat_ms >= 2000u)) {
        g_last_stat_ms = now_ms;
        print_stat_line();
    }

    const uint32_t elapsed = millis() - frame_start_ms;
    const uint32_t sleep_ms = (elapsed < 33u) ? (33u - elapsed) : 1u;
    vTaskDelay(pdMS_TO_TICKS(sleep_ms));
}
