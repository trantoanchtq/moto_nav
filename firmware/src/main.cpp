#include <Arduino.h>
#include <NimBLEDevice.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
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
#include "hud_240x320.hpp"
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
static bool g_invert_color = LCD_INVERT_COLOR;
static bool g_ble_slow_adv_applied = false;
static uint32_t g_adv_start_ms = 0u;
static uint32_t g_frame_idx = 0u;
static uint32_t g_last_stat_ms = 0u;
static int64_t g_last_render_us = 0;
static int64_t g_boot_bench_us = 0;
static uint32_t g_dma_timeouts = 0u;
static uint32_t g_draw_errs = 0u;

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
        const uint16_t mtu = srv->getPeerMTU(desc->conn_handle);
        g_ble_peer_mtu.store(mtu);
        g_ble_connected.store(true);
        g_ble_evt_connected.store(true);
        Serial.printf("[BLE] connect handle=%u mtu=%u\n",
                      static_cast<unsigned>(desc->conn_handle),
                      static_cast<unsigned>(mtu));
    }
    void onDisconnect(NimBLEServer*) override {
        g_ble_connected.store(false);
        g_ble_evt_disconnected.store(true);
        Serial.println("[BLE] disconnect");
    }
    void onMTUChange(uint16_t MTU, ble_gap_conn_desc*) override {
        g_ble_peer_mtu.store(MTU);
        Serial.printf("[BLE] mtu=%u\n", static_cast<unsigned>(MTU));
    }
};

class MotoTxCallbacks : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic*, ble_gap_conn_desc* desc, uint16_t subValue) override {
        uint16_t mtu = g_ble_peer_mtu.load();
        if (subValue > 0u) {
            NimBLEServer* srv = NimBLEDevice::getServer();
            if (srv && desc) {
                mtu = srv->getPeerMTU(desc->conn_handle);
                g_ble_peer_mtu.store(mtu);
                srv->updateConnParams(desc->conn_handle, 12, 24, 0, 400);
            }
            g_ble_evt_subscribed.store(true);
        }
        Serial.printf("[BLE] subscribe sub=%u mtu=%u\n",
                      static_cast<unsigned>(subValue),
                      static_cast<unsigned>(mtu));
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

static void send_st7789_panel_regs(bool full_delay) {
    if (!g_panel_io) return;
    static const uint8_t porctrl[] = {0x0C, 0x0C, 0x00, 0x33, 0x33};
    static const uint8_t gctrl[] = {0x35};
    static const uint8_t vcoms[] = {0x19};
    static const uint8_t lcmctrl[] = {0x2C};
    static const uint8_t vdvvrhen[] = {0x01};
    static const uint8_t vrhs[] = {0x12};
    static const uint8_t vdvs[] = {0x20};
    static const uint8_t frctrl2[] = {0x0F};
    static const uint8_t pwctrl1[] = {0xA4, 0xA1};
    static const uint8_t pvgam[] = {0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F, 0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23};
    static const uint8_t nvgam[] = {0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2C, 0x3F, 0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23};
    static const uint8_t colmod[] = {0x55};
    static const uint8_t madctl[] = {0x00};
    esp_lcd_panel_io_tx_param(g_panel_io, 0xB2, porctrl, sizeof(porctrl));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xB7, gctrl, sizeof(gctrl));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xBB, vcoms, sizeof(vcoms));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xC0, lcmctrl, sizeof(lcmctrl));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xC2, vdvvrhen, sizeof(vdvvrhen));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xC3, vrhs, sizeof(vrhs));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xC4, vdvs, sizeof(vdvs));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xC6, frctrl2, sizeof(frctrl2));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xD0, pwctrl1, sizeof(pwctrl1));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xE0, pvgam, sizeof(pvgam));
    esp_lcd_panel_io_tx_param(g_panel_io, 0xE1, nvgam, sizeof(nvgam));
    esp_lcd_panel_io_tx_param(g_panel_io, 0x3A, colmod, sizeof(colmod));
    esp_lcd_panel_io_tx_param(g_panel_io, 0x36, madctl, sizeof(madctl));
    esp_lcd_panel_io_tx_param(g_panel_io, g_invert_color ? 0x21 : 0x20, nullptr, 0);
    esp_lcd_panel_io_tx_param(g_panel_io, 0x11, nullptr, 0);
    if (full_delay) vTaskDelay(pdMS_TO_TICKS(120));
    esp_lcd_panel_io_tx_param(g_panel_io, 0x29, nullptr, 0);
    if (full_delay) vTaskDelay(pdMS_TO_TICKS(20));
}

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
    Serial.printf("[LCD] spi_bus_initialize err=%d sck=%d mosi=%d\n", err, PIN_LCD_SCK, PIN_LCD_MOSI);
    if (err != ESP_OK) {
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
    Serial.printf("[LCD] new_panel_io_spi err=%d hz=%u cs=%d dc=%d rst=%d\n",
                  err, static_cast<unsigned>(LCD_SPI_HZ), PIN_LCD_CS, PIN_LCD_DC, PIN_LCD_RST);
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
    Serial.printf("[LCD] new_panel_st7789 err=%d panel=%p\n", err, g_panel);
    if (err == ESP_OK && g_panel) {
        esp_err_t e_rst = esp_lcd_panel_reset(g_panel);
        vTaskDelay(pdMS_TO_TICKS(150));
        esp_err_t e_init = esp_lcd_panel_init(g_panel);
        vTaskDelay(pdMS_TO_TICKS(120));
        send_st7789_panel_regs(true);
        esp_err_t e_inv = esp_lcd_panel_invert_color(g_panel, g_invert_color);
        esp_err_t e_on = esp_lcd_panel_disp_on_off(g_panel, true);
        Serial.printf("[LCD] rst=%d init=%d inv=%d(%d) on=%d\n", e_rst, e_init, e_inv, g_invert_color ? 1 : 0, e_on);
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
    NimBLEDevice::setPower(ESP_PWR_LVL_P3);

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
    const unsigned sub_cnt = g_tx_char ? static_cast<unsigned>(g_tx_char->getSubscribedCount()) : 0u;
    Serial.printf("[STAT] lcd=%d ble=%d sub=%u mtu=%u rx_ok=%u rx_err=%u drop=%u dma_to=%u draw_err=%u tiles=%u/9 boot_us=%lld render_us=%lld free_int=%u min_free=%u largest=%u\n",
                  g_panel ? 1 : 0,
                  g_ble_connected.load() ? 1 : 0,
                  sub_cnt,
                  static_cast<unsigned>(g_ble_peer_mtu.load()),
                  static_cast<unsigned>(g_engine.rx_msgs_ok()),
                  static_cast<unsigned>(g_engine.rx_msgs_err()),
                  static_cast<unsigned>(g_engine.rx_dropped_bytes()),
                  static_cast<unsigned>(g_dma_timeouts),
                  static_cast<unsigned>(g_draw_errs),
                  static_cast<unsigned>(tiles_used),
                  static_cast<long long>(g_boot_bench_us),
                  static_cast<long long>(g_last_render_us),
                  static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
}

static void draw_ota_ui(const char* title, const char* line1, const char* line2, int progress_pct) {
    if (!g_panel || !g_dma_done_sem) return;
    int buf_idx = 0;
    for (int y = 0; y < MOTO_SCREEN_H; y += MOTO_BAND_H) {
        const int bh = (y + MOTO_BAND_H <= MOTO_SCREEN_H) ? MOTO_BAND_H : (MOTO_SCREEN_H - y);
        uint16_t* px = g_band_buf[buf_idx];
        if (!px) break;
        render_ota_band(MOTO_SCREEN_W, MOTO_SCREEN_H, g_engine.state().view_cfg.theme,
                        title, line1, line2, progress_pct, y, bh, px, true);
        if (xSemaphoreTake(g_dma_done_sem, pdMS_TO_TICKS(250)) == pdTRUE) {
            if (esp_lcd_panel_draw_bitmap(g_panel, 0, y, MOTO_SCREEN_W, y + bh, px) != ESP_OK) {
                ++g_draw_errs;
                xSemaphoreGive(g_dma_done_sem);
            }
        } else {
            ++g_dma_timeouts;
        }
        buf_idx ^= 1;
    }
    if (xSemaphoreTake(g_dma_done_sem, pdMS_TO_TICKS(250)) == pdTRUE) {
        xSemaphoreGive(g_dma_done_sem);
    }
}

static void run_wifi_ota_mode() {
    static constexpr const char* kOtaSsid = "MotoNav-OTA";
    static constexpr const char* kOtaPass = "12345678";
    static constexpr uint32_t kOtaIdleTimeoutMs = 300000u;
    static const char kOtaHtml[] =
        "<!DOCTYPE html><html lang='vi'><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>MotoNav OTA</title>"
        "<style>body{font-family:system-ui,sans-serif;background:#141413;color:#faf9f5;max-width:420px;margin:24px auto;padding:0 16px}"
        ".c{background:#262522;padding:20px;border-radius:14px;border:1px solid #45433e}"
        "button,input[type=submit]{width:100%;padding:12px;border-radius:10px;border:0;font-size:16px;font-weight:600;margin-top:12px}"
        ".p{background:#d97757;color:#141413}.q{background:#3a3936;color:#faf9f5}"
        "progress{width:100%;height:18px;margin-top:12px}#s{margin-top:12px;font-size:14px;color:#bdbab0}</style></head>"
        "<body><div class='c'><h2>MotoNav OTA Wi-Fi</h2>"
        "<p style='color:#bdbab0;font-size:14px'>Thiết bị: " MOTO_HW_NAME "</p>"
        "<form id='f'><input type='file' id='bin' accept='.bin' required>"
        "<button class='p' type='submit'>Nạp firmware (.bin)</button></form>"
        "<progress id='pb' value='0' max='100' hidden></progress>"
        "<div id='s'>Chọn file firmware.bin rồi bấm nạp.</div>"
        "<button class='q' onclick=\"fetch('/reboot',{method:'POST'}).then(()=>document.getElementById('s').textContent='Đang khởi động lại...')\">Thoát OTA &amp; Khởi động lại</button>"
        "</div><script>"
        "document.getElementById('f').onsubmit=e=>{e.preventDefault();"
        "const fi=document.getElementById('bin').files[0];if(!fi)return;"
        "const fd=new FormData();fd.append('update',fi);"
        "const pb=document.getElementById('pb'),st=document.getElementById('s');"
        "pb.hidden=false;pb.value=0;st.textContent='Đang tải lên...';"
        "const x=new XMLHttpRequest();x.open('POST','/update',true);"
        "x.upload.onprogress=ev=>{if(ev.lengthComputable){const pct=Math.round(ev.loaded*100/ev.total);pb.value=pct;st.textContent='Đang nạp: '+pct+'%';}};"
        "x.onload=()=>{st.textContent=x.status===200?'Nạp xong! Đang khởi động lại...':'Lỗi: '+x.responseText;};"
        "x.onerror=()=>{st.textContent='Mất kết nối trong khi nạp.';};x.send(fd);};"
        "</script></body></html>";

    Serial.println("[OTA] Entering Wi-Fi Web OTA mode");
    g_ble_connected.store(false);
    NimBLEDevice::deinit(true);
    vTaskDelay(pdMS_TO_TICKS(100));

    WiFi.persistent(false);
    WiFi.mode(WIFI_AP);
    WiFi.softAP(kOtaSsid, kOtaPass);
    Serial.printf("[OTA] AP=%s IP=%s\n", kOtaSsid, WiFi.softAPIP().toString().c_str());
    draw_ota_ui("Nạp OTA Wi-Fi", "Wi-Fi: MotoNav-OTA", "MK: 12345678 · 192.168.4.1", -1);

    WebServer server(80);
    bool upload_active = false;
    bool upload_failed = false;
    bool upload_ok = false;
    bool magic_checked = false;
    uint32_t bytes_written = 0u;
    uint32_t last_ui_bytes = 0u;
    size_t content_len = 0u;
    uint32_t last_activity_ms = millis();
    char err_msg[64] = {};

    server.on("/", HTTP_GET, [&]() {
        last_activity_ms = millis();
        server.send(200, "text/html; charset=utf-8", kOtaHtml);
    });

    server.on("/reboot", HTTP_POST, [&]() {
        server.send(200, "text/plain", "Rebooting");
        delay(300);
        ESP.restart();
    });

    server.on("/update", HTTP_POST,
        [&]() {
            if (upload_ok && !Update.hasError() && !upload_failed) {
                server.send(200, "text/plain", "OK");
                draw_ota_ui("Nạp xong!", "Đang khởi động lại...", "MotoNav v2.1", 100);
                delay(800);
                ESP.restart();
            } else {
                const char* msg = err_msg[0] ? err_msg : Update.errorString();
                server.send(upload_failed ? 400 : 500, "text/plain", msg);
                draw_ota_ui("Lỗi nạp OTA", msg, "Chọn lại file .bin để thử", -1);
            }
            upload_active = false;
            last_activity_ms = millis();
        },
        [&]() {
            HTTPUpload& up = server.upload();
            last_activity_ms = millis();
            if (up.status == UPLOAD_FILE_START) {
                upload_active = true;
                upload_failed = false;
                upload_ok = false;
                magic_checked = false;
                bytes_written = 0u;
                last_ui_bytes = 0u;
                err_msg[0] = '\0';
                content_len = server.header("Content-Length").toInt();
                Serial.printf("[OTA] Start: %s (content_len=%u)\n",
                              up.filename.c_str(), static_cast<unsigned>(content_len));
                draw_ota_ui("Đang nạp OTA", "Không tắt nguồn", "Bắt đầu ghi Flash...", 0);
            } else if (up.status == UPLOAD_FILE_WRITE) {
                if (upload_failed || up.currentSize == 0u) return;
                if (!magic_checked) {
                    magic_checked = true;
                    if (up.buf[0] != 0xE9u) {
                        upload_failed = true;
                        std::snprintf(err_msg, sizeof(err_msg), "File không hợp lệ (byte đầu != 0xE9)");
                        Serial.printf("[OTA] Rejected magic 0x%02X\n", up.buf[0]);
                        return;
                    }
                    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
                        upload_failed = true;
                        std::snprintf(err_msg, sizeof(err_msg), "Update.begin lỗi");
                        Serial.printf("[OTA] begin err: %s\n", Update.errorString());
                        return;
                    }
                }
                const size_t w = Update.write(up.buf, up.currentSize);
                if (w != up.currentSize) {
                    upload_failed = true;
                    std::snprintf(err_msg, sizeof(err_msg), "Ghi Flash lỗi");
                    Serial.printf("[OTA] write err: %s\n", Update.errorString());
                    Update.abort();
                    return;
                }
                bytes_written += static_cast<uint32_t>(w);
                if (bytes_written - last_ui_bytes >= 65536u) {
                    last_ui_bytes = bytes_written;
                    int pct = 50;
                    if (content_len > 1024u) {
                        pct = static_cast<int>((static_cast<uint64_t>(bytes_written) * 100u) / content_len);
                        if (pct > 99) pct = 99;
                    } else {
                        pct = static_cast<int>(5u + ((bytes_written / 65536u) * 7u) % 90u);
                    }
                    char kb[32];
                    std::snprintf(kb, sizeof(kb), "Đã ghi %u KB", static_cast<unsigned>(bytes_written / 1024u));
                    draw_ota_ui("Đang nạp OTA", "Không tắt nguồn", kb, pct);
                }
            } else if (up.status == UPLOAD_FILE_END) {
                if (!upload_failed && magic_checked) {
                    if (Update.end(true)) {
                        upload_ok = true;
                        Serial.printf("[OTA] Success: %u bytes\n", static_cast<unsigned>(bytes_written));
                    } else {
                        upload_failed = true;
                        std::snprintf(err_msg, sizeof(err_msg), "Update.end lỗi");
                        Serial.printf("[OTA] end err: %s\n", Update.errorString());
                    }
                } else if (!upload_failed) {
                    upload_failed = true;
                    std::snprintf(err_msg, sizeof(err_msg), "File rỗng");
                }
            } else if (up.status == UPLOAD_FILE_ABORTED) {
                if (magic_checked && !upload_failed) Update.abort();
                upload_failed = true;
                upload_active = false;
                std::snprintf(err_msg, sizeof(err_msg), "Bị huỷ giữa chừng");
            }
        }
    );

    const char* hdrs[] = {"Content-Length"};
    server.collectHeaders(hdrs, 1);
    server.begin();

    for (;;) {
        server.handleClient();
        if (!upload_active && (millis() - last_activity_ms >= kOtaIdleTimeoutMs)) {
            Serial.println("[OTA] Idle timeout -> rebooting");
            ESP.restart();
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void setup() {
    Serial.begin(115200);
    if (PIN_BTN_USER >= 0) pinMode(PIN_BTN_USER, INPUT_PULLUP);
    if (PIN_BTN_ZOOM_IN >= 0) pinMode(PIN_BTN_ZOOM_IN, INPUT_PULLUP);
    if (PIN_BTN_ZOOM_OUT >= 0) pinMode(PIN_BTN_ZOOM_OUT, INPUT_PULLUP);
    pinMode(PIN_ACC_SENSE, INPUT);
#ifndef MOTO_NO_LCD_BENCH
    // ponytail: Q1 backlight circuit on the 2.8" TFT V1.1 flickers under 5 kHz LEDC PWM;
    // drive BL solid DC HIGH (verified flicker-free on hardware; upgrade to RC/constant-current driver if dimming is needed).
    pinMode(PIN_LCD_BL, OUTPUT);
    digitalWrite(PIN_LCD_BL, HIGH);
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
        else if ((ch == 'I' || ch == 'i') && g_panel) {
            g_invert_color = !g_invert_color;
            esp_lcd_panel_invert_color(g_panel, g_invert_color);
            Serial.printf("[LCD] invert=%d\n", g_invert_color ? 1 : 0);
        } else if (ch == 'O' || ch == 'o') {
            run_wifi_ota_mode();
        } else if ((ch == 'R' || ch == 'r') && g_panel) {
            esp_lcd_panel_reset(g_panel);
            vTaskDelay(pdMS_TO_TICKS(150));
            esp_lcd_panel_init(g_panel);
            vTaskDelay(pdMS_TO_TICKS(120));
            send_st7789_panel_regs(true);
            esp_lcd_panel_disp_on_off(g_panel, true);
            Serial.println("[LCD] reinit done");
        }
    }

    // 1. Drain SPSC RX ring into MapState & push queued STATUS/ACK notifications when subscribed
    g_engine.process_rx(now_ms);
    if (g_engine.consume_ota_request()) {
        vTaskDelay(pdMS_TO_TICKS(200));
        run_wifi_ota_mode();
    }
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
                    ++g_draw_errs;
                    xSemaphoreGive(g_dma_done_sem);
                }
            } else {
                ++g_dma_timeouts;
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
        } else {
            ++g_dma_timeouts;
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
