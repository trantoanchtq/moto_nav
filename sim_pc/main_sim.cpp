#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#ifdef MOTONAV_USE_SDL2
#include <SDL2/SDL.h>
#endif

#include "../core/font_vn.hpp"
#include "../core/moto_nav_engine.hpp"
#include "../tests/png_writer.hpp"

using namespace motonav;

namespace {

constexpr int kScale = 2;
constexpr int kLcdW = kDefaultW * kScale; // 480
constexpr int kLcdH = kDefaultH * kScale; // 640
constexpr int kPanelH = 124;
constexpr int kWinW = kLcdW;              // 480
constexpr int kWinH = kLcdH + kPanelH;    // 764

enum BtnId {
    BTN_ZOOM_IN = 0,
    BTN_ZOOM_OUT,
    BTN_ZOOM_AUTO,
    BTN_NORTH_UP,
    BTN_THEME,
    BTN_MODE,
    BTN_RECENTER,
    BTN_SNAPSHOT,
    BTN_PAN_LEFT,
    BTN_PAN_UP,
    BTN_PAN_DOWN,
    BTN_PAN_RIGHT,
    BTN_PAUSE,
    BTN_COUNT
};

struct BezelButton {
    BtnId id;
    int x;
    int y; // relative to bezel top (kLcdH)
    int w;
    int h;
    const char* label;
};

constexpr BezelButton kBezelButtons[BTN_COUNT] = {
    {BTN_ZOOM_IN,   8,   6, 110, 34, "ZOOM +"},
    {BTN_ZOOM_OUT,  124, 6, 110, 34, "ZOOM -"},
    {BTN_ZOOM_AUTO, 240, 6, 112, 34, "AUTO Z"},
    {BTN_NORTH_UP,  358, 6, 114, 34, "BẮC / XE"},

    {BTN_THEME,     8,   46, 110, 34, "ĐÊM/NẮNG"},
    {BTN_MODE,      124, 46, 110, 34, "CHẾ ĐỘ"},
    {BTN_RECENTER,  240, 46, 112, 34, "TÂM XE"},
    {BTN_SNAPSHOT,  358, 46, 114, 34, "CHỤP PNG"},

    {BTN_PAN_LEFT,  8,   86,  76, 32, "< TRÁI"},
    {BTN_PAN_UP,    90,  86,  76, 32, "^ LÊN"},
    {BTN_PAN_DOWN,  172, 86,  78, 32, "v XUỐNG"},
    {BTN_PAN_RIGHT, 256, 86,  76, 32, "PHẢI >"},
    {BTN_PAUSE,     338, 86, 134, 32, "DỪNG / CHẠY"},
};

int hit_bezel_button(int mx, int my) {
    if (my < kLcdH || my >= kWinH) return -1;
    const int by = my - kLcdH;
    for (int i = 0; i < BTN_COUNT; ++i) {
        const auto& b = kBezelButtons[i];
        if (mx >= b.x && mx < b.x + b.w && by >= b.y && by < b.y + b.h) {
            return i;
        }
    }
    return -1;
}

void draw_bezel_panel(uint16_t* panel_px, const MotoNavEngine& engine,
                      bool paused, int hover_idx, int flash_idx, uint64_t now_ms, uint64_t flash_until_ms) {
    const uint16_t c_panel_bg = rgb565(18, 22, 30);
    const uint16_t c_sep = rgb565(58, 72, 96);
    const uint16_t c_btn_bg = rgb565(34, 42, 56);
    const uint16_t c_btn_hover = rgb565(48, 60, 80);
    const uint16_t c_btn_press = rgb565(80, 125, 195);
    const uint16_t c_btn_border = rgb565(78, 96, 124);
    const uint16_t c_active_green = rgb565(20, 118, 64);
    const uint16_t c_active_cyan = rgb565(20, 102, 148);
    const uint16_t c_active_amber = rgb565(168, 96, 16);
    const uint16_t c_text = rgb565(242, 246, 252);

    fill_rect_band(panel_px, kWinW, 0, kPanelH, 0, 0, kWinW, kPanelH, c_panel_bg, false);
    fill_rect_band(panel_px, kWinW, 0, kPanelH, 0, 0, kWinW, 2, c_sep, false);

    const auto& st = engine.state();
    const bool is_panned = (st.pan_x_u != 0 || st.pan_y_u != 0);

    for (int i = 0; i < BTN_COUNT; ++i) {
        const auto& b = kBezelButtons[i];
        uint16_t bg = c_btn_bg;
        if (b.id == BTN_ZOOM_AUTO && st.view_cfg.zoom_mode == 0u) bg = c_active_green;
        else if (b.id == BTN_NORTH_UP && st.north_up) bg = c_active_cyan;
        else if (b.id == BTN_RECENTER && is_panned) bg = c_active_amber;
        else if (b.id == BTN_PAUSE && paused) bg = c_active_amber;
        else if (i == hover_idx) bg = c_btn_hover;

        if (i == flash_idx && now_ms < flash_until_ms) {
            bg = c_btn_press;
        }

        fill_rect_band(panel_px, kWinW, 0, kPanelH, b.x, b.y, b.w, b.h, bg, false);
        fill_rect_band(panel_px, kWinW, 0, kPanelH, b.x, b.y, b.w, 1, c_btn_border, false);
        fill_rect_band(panel_px, kWinW, 0, kPanelH, b.x, b.y + b.h - 1, b.w, 1, c_btn_border, false);
        fill_rect_band(panel_px, kWinW, 0, kPanelH, b.x, b.y, 1, b.h, c_btn_border, false);
        fill_rect_band(panel_px, kWinW, 0, kPanelH, b.x + b.w - 1, b.y, 1, b.h, c_btn_border, false);

        const int tw = measure_text_px(kFontVn16, b.label, std::strlen(b.label));
        const int tx = b.x + (b.w - tw) / 2;
        const int ty = b.y + (b.h / 2) + 6;
        draw_text_band(panel_px, kWinW, 0, kPanelH, tx, ty, kFontVn16, b.label, std::strlen(b.label), c_text, false);
    }
}

struct TraceHeader {
    char magic[4]; // "MNT2"
    uint32_t version;
};

struct TraceRecordHdr {
    uint32_t t_ms;
    uint32_t len;
};

struct SimConfig {
    uint16_t port = 9021u;
    std::string record_path;
    std::string replay_path;
    std::string screenshot_dir = "moto_nav/tests/out/frames";
    std::string usb_port;
    bool headless = false;
    bool exit_on_disconnect = false;
    uint8_t initial_theme = 0u;
    uint32_t max_seconds = 0u;
};

void print_usage() {
    std::printf(
        "MotoNav v2.1 PC Simulator\n"
        "Usage: sim_pc [options]\n"
        "  --port <N>             TCP LAN listen port (default 9021)\n"
        "  --record <file>        Record incoming Protocol v2.1 bytes\n"
        "  --replay <file>        Replay recorded trace file\n"
        "  --usb-mirror <COMx>    Receive RGB565 bands from ESP32 USB CDC mirror\n"
        "  --screenshot-dir <dir> Directory for PNG screenshots\n"
        "  --theme night|sunlight Initial theme\n"
        "  --headless             Run without GUI window\n"
        "  --max-seconds <N>      Auto-exit after N seconds\n"
        "Controls: Click bezel buttons / Mouse wheel zoom / Drag map to pan\n"
        "Keys: [+/-] Zoom  [0/Z] Auto Zoom  [N] North-Up  [Arrows] Pan  [C] Recenter\n"
        "      [L] Cycle Lanes  [K] Cycle Signs  [T] Theme  [M] Mode  [S] PNG  [Space] Pause  [Esc] Quit\n"
    );
}

bool parse_args(int argc, char** argv, SimConfig& cfg) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h") {
            print_usage();
            return false;
        } else if (a == "--port" && i + 1 < argc) {
            cfg.port = static_cast<uint16_t>(std::atoi(argv[++i]));
        } else if (a == "--record" && i + 1 < argc) {
            cfg.record_path = argv[++i];
        } else if (a == "--replay" && i + 1 < argc) {
            cfg.replay_path = argv[++i];
        } else if (a == "--usb-mirror" && i + 1 < argc) {
            cfg.usb_port = argv[++i];
        } else if (a == "--screenshot-dir" && i + 1 < argc) {
            cfg.screenshot_dir = argv[++i];
        } else if (a == "--theme" && i + 1 < argc) {
            const std::string t = argv[++i];
            cfg.initial_theme = (t == "sunlight" || t == "1") ? 1u : 0u;
        } else if (a == "--headless") {
            cfg.headless = true;
        } else if (a == "--exit-on-disconnect") {
            cfg.exit_on_disconnect = true;
        } else if (a == "--max-seconds" && i + 1 < argc) {
            cfg.max_seconds = static_cast<uint32_t>(std::atoi(argv[++i]));
        }
    }
    return true;
}

class TcpServer {
public:
    bool start(uint16_t port) {
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        wsa_ok_ = true;

        listen_sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_sock_ == INVALID_SOCKET) return false;

        BOOL reuse = TRUE;
        setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        u_long nb = 1;
        ioctlsocket(listen_sock_, FIONBIO, &nb);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(port);
        if (bind(listen_sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            return false;
        }
        if (listen(listen_sock_, 2) == SOCKET_ERROR) {
            return false;
        }
        return true;
    }

    bool poll_accept() {
        if (listen_sock_ == INVALID_SOCKET) return false;
        SOCKET c = accept(listen_sock_, nullptr, nullptr);
        if (c == INVALID_SOCKET) return false;
        if (client_sock_ != INVALID_SOCKET) closesocket(client_sock_);
        client_sock_ = c;
        tx_buf_.clear();
        u_long nb = 1;
        ioctlsocket(client_sock_, FIONBIO, &nb);
        BOOL nodelay = TRUE;
        setsockopt(client_sock_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        return true;
    }

    int recv_bytes(uint8_t* dst, int cap) {
        if (client_sock_ == INVALID_SOCKET) return 0;
        const int r = recv(client_sock_, reinterpret_cast<char*>(dst), cap, 0);
        if (r > 0) return r;
        if (r == 0) {
            closesocket(client_sock_);
            client_sock_ = INVALID_SOCKET;
            tx_buf_.clear();
            return -1;
        }
        const int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) return 0;
        closesocket(client_sock_);
        client_sock_ = INVALID_SOCKET;
        tx_buf_.clear();
        return -1;
    }

    void send_bytes(const uint8_t* data, size_t len) {
        if (client_sock_ == INVALID_SOCKET || !data || len == 0u) return;
        tx_buf_.insert(tx_buf_.end(), data, data + len);
        flush_tx();
    }

    void flush_tx() {
        if (client_sock_ == INVALID_SOCKET || tx_buf_.empty()) return;
        size_t sent_total = 0u;
        while (sent_total < tx_buf_.size()) {
            const int chunk = static_cast<int>(std::min<size_t>(tx_buf_.size() - sent_total, 4096u));
            const int w = send(client_sock_, reinterpret_cast<const char*>(tx_buf_.data() + sent_total), chunk, 0);
            if (w > 0) {
                sent_total += static_cast<size_t>(w);
            } else {
                const int err = WSAGetLastError();
                if (err != WSAEWOULDBLOCK) {
                    closesocket(client_sock_);
                    client_sock_ = INVALID_SOCKET;
                    tx_buf_.clear();
                    return;
                }
                break;
            }
        }
        if (sent_total > 0u) {
            tx_buf_.erase(tx_buf_.begin(), tx_buf_.begin() + static_cast<ptrdiff_t>(sent_total));
        }
    }

    bool has_client() const { return client_sock_ != INVALID_SOCKET; }

    ~TcpServer() {
        if (client_sock_ != INVALID_SOCKET) closesocket(client_sock_);
        if (listen_sock_ != INVALID_SOCKET) closesocket(listen_sock_);
        if (wsa_ok_) WSACleanup();
    }

private:
    bool wsa_ok_ = false;
    SOCKET listen_sock_ = INVALID_SOCKET;
    SOCKET client_sock_ = INVALID_SOCKET;
    std::vector<uint8_t> tx_buf_;
};

class UsbMirrorReceiver {
public:
    bool open(const std::string& com_port) {
        if (com_port.empty()) return false;
        std::string path = "\\\\.\\" + com_port;
        h_ = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) return false;
        DCB dcb{};
        dcb.DCBlength = sizeof(dcb);
        if (GetCommState(h_, &dcb)) {
            dcb.BaudRate = CBR_115200;
            dcb.ByteSize = 8;
            dcb.Parity = NOPARITY;
            dcb.StopBits = ONESTOPBIT;
            dcb.fDtrControl = DTR_CONTROL_ENABLE;
            dcb.fRtsControl = RTS_CONTROL_ENABLE;
            SetCommState(h_, &dcb);
        }
        COMMTIMEOUTS to{};
        to.ReadIntervalTimeout = MAXDWORD;
        SetCommTimeouts(h_, &to);
        PurgeComm(h_, PURGE_RXCLEAR | PURGE_TXCLEAR);
        const char start_cmd = '1';
        DWORD written = 0;
        WriteFile(h_, &start_cmd, 1, &written, nullptr);
        return true;
    }

    bool poll(uint16_t* fb, int w, int h) {
        if (h_ == INVALID_HANDLE_VALUE) return false;
        uint8_t tmp[16384];
        for (int pass = 0; pass < 4; ++pass) {
            DWORD got = 0;
            if (!ReadFile(h_, tmp, sizeof(tmp), &got, nullptr) || got == 0) break;
            buf_.insert(buf_.end(), tmp, tmp + got);
        }
        if (buf_.size() > 524288u) {
            buf_.erase(buf_.begin(), buf_.end() - 262144u);
        }
        bool updated = false;
        // Packet: [0xAA][0x55][u16 y0][u16 bh][u16 bw][bw*bh*2 RGB565]
        while (buf_.size() >= 8u) {
            auto it = std::find(buf_.begin(), buf_.end(), 0xAAu);
            if (it == buf_.end()) { buf_.clear(); break; }
            if (it != buf_.begin()) buf_.erase(buf_.begin(), it);
            if (buf_.size() < 8u) break;
            if (buf_[1] != 0x55u) { buf_.erase(buf_.begin()); continue; }
            const uint16_t y0 = static_cast<uint16_t>(buf_[2] | (buf_[3] << 8));
            const uint16_t bh = static_cast<uint16_t>(buf_[4] | (buf_[5] << 8));
            const uint16_t bw = static_cast<uint16_t>(buf_[6] | (buf_[7] << 8));
            const size_t need = 8u + static_cast<size_t>(bw) * bh * 2u;
            if (bw != w || bh > h || y0 + bh > h) {
                buf_.erase(buf_.begin(), buf_.begin() + 2);
                continue;
            }
            if (buf_.size() < need) break;
            const size_t px_cnt = static_cast<size_t>(bw) * bh;
            staging_.resize(static_cast<size_t>(w) * h, 0u);
            uint16_t* dst = staging_.data() + static_cast<size_t>(y0) * w;
            const uint8_t* src = buf_.data() + 8;
            for (size_t i = 0; i < px_cnt; ++i) {
                // ESP32 renders bands byte-swapped (big-endian RGB565 for SPI DMA) -> swap back to host order
                dst[i] = static_cast<uint16_t>((static_cast<uint16_t>(src[i * 2]) << 8) | src[i * 2 + 1]);
            }
            buf_.erase(buf_.begin(), buf_.begin() + need);
            if (y0 + bh >= h) {
                std::memcpy(fb, staging_.data(), static_cast<size_t>(w) * h * sizeof(uint16_t));
                updated = true;
            }
        }
        return updated;
    }

    ~UsbMirrorReceiver() {
        if (h_ != INVALID_HANDLE_VALUE) {
            const char stop_cmd = '0';
            DWORD written = 0;
            WriteFile(h_, &stop_cmd, 1, &written, nullptr);
            CloseHandle(h_);
        }
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
    std::vector<uint8_t> buf_;
    std::vector<uint16_t> staging_;
};

#ifndef MOTONAV_USE_SDL2
struct Win32State {
    HWND hwnd = nullptr;
    bool running = true;
    int key_action = 0;
    int mouse_click_x = -1;
    int mouse_click_y = -1;
    int mouse_wheel_delta = 0;
};

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<Win32State*>(GetWindowLongPtrA(hwnd, GWLP_USERDATA));
    if (msg == WM_CLOSE || msg == WM_DESTROY) {
        if (st) st->running = false;
        PostQuitMessage(0);
        return 0;
    }
    if (msg == WM_KEYDOWN && st) {
        st->key_action = static_cast<int>(wp);
        if (wp == VK_ESCAPE) st->running = false;
    } else if (msg == WM_LBUTTONDOWN && st) {
        st->mouse_click_x = static_cast<int>(static_cast<short>(LOWORD(lp)));
        st->mouse_click_y = static_cast<int>(static_cast<short>(HIWORD(lp)));
    } else if (msg == WM_MOUSEWHEEL && st) {
        st->mouse_wheel_delta += GET_WHEEL_DELTA_WPARAM(wp);
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}
#endif

} // namespace

int main(int argc, char** argv) {
    SimConfig cfg;
    if (!parse_args(argc, argv, cfg)) return 0;

    CreateDirectoryA(cfg.screenshot_dir.c_str(), nullptr);

    MotoNavEngine engine;
    engine.init(HW_PC_SIM, kDefaultW, kDefaultH, CAP_NONE, 0x20261217u);
    engine.mutable_state().view_cfg.theme = cfg.initial_theme;

    TcpServer tcp;
    if (cfg.replay_path.empty() && cfg.usb_port.empty()) {
        if (!tcp.start(cfg.port)) {
            std::fprintf(stderr, "Failed to bind TCP port %u\n", cfg.port);
            return 1;
        }
        std::printf("sim_pc listening on 127.0.0.1:%u\n", cfg.port);
    }

    std::ofstream rec_file;
    if (!cfg.record_path.empty()) {
        rec_file.open(cfg.record_path, std::ios::binary);
        if (rec_file.good()) {
            TraceHeader th{{'M', 'N', 'T', '2'}, 1u};
            rec_file.write(reinterpret_cast<const char*>(&th), sizeof(th));
            std::printf("Recording trace to %s\n", cfg.record_path.c_str());
        }
    }

    struct ReplayChunk { uint32_t t_ms; std::vector<uint8_t> data; };
    std::vector<ReplayChunk> replay_chunks;
    size_t replay_idx = 0u;
    if (!cfg.replay_path.empty()) {
        std::ifstream rf(cfg.replay_path, std::ios::binary);
        if (!rf.good()) {
            std::fprintf(stderr, "Failed to open replay file: %s\n", cfg.replay_path.c_str());
            return 1;
        }
        TraceHeader th{};
        rf.read(reinterpret_cast<char*>(&th), sizeof(th));
        if (std::memcmp(th.magic, "MNT2", 4) != 0) {
            std::fprintf(stderr, "Invalid trace header\n");
            return 1;
        }
        while (rf.good()) {
            TraceRecordHdr rh{};
            rf.read(reinterpret_cast<char*>(&rh), sizeof(rh));
            if (!rf.good()) break;
            if (rh.len > 65536u) break;
            ReplayChunk c;
            c.t_ms = rh.t_ms;
            if (rh.len > 0u) {
                c.data.resize(rh.len);
                rf.read(reinterpret_cast<char*>(c.data.data()), rh.len);
                if (rf.gcount() != static_cast<std::streamsize>(rh.len)) break;
            }
            replay_chunks.push_back(std::move(c));
        }
        std::printf("Loaded %zu trace chunks from %s\n", replay_chunks.size(), cfg.replay_path.c_str());
    }

    UsbMirrorReceiver usb_rx;
    if (!cfg.usb_port.empty()) {
        if (!usb_rx.open(cfg.usb_port)) {
            std::fprintf(stderr, "Failed to open USB mirror %s\n", cfg.usb_port.c_str());
            return 1;
        }
        std::printf("USB CDC mirror attached on %s\n", cfg.usb_port.c_str());
    }

#ifdef MOTONAV_USE_SDL2
    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    SDL_Texture* tex_lcd = nullptr;
    SDL_Texture* tex_panel = nullptr;
    if (!cfg.headless) {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
            return 1;
        }
        win = SDL_CreateWindow("MotoNav v2.1 Simulator (240x320 @ 2x + Hardware Controls)",
                               SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               kWinW, kWinH, SDL_WINDOW_SHOWN);
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        tex_lcd = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, kDefaultW, kDefaultH);
        tex_panel = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, kWinW, kPanelH);
    }
#else
    Win32State w32;
    if (!cfg.headless) {
        WNDCLASSA wc{};
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.lpszClassName = "MotoNavSimClass";
        RegisterClassA(&wc);
        RECT rc{0, 0, kWinW, kWinH};
        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        w32.hwnd = CreateWindowA(wc.lpszClassName, "MotoNav v2.1 Simulator (Win32 GDI 2x)",
                                 WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 CW_USEDEFAULT, CW_USEDEFAULT,
                                 rc.right - rc.left, rc.bottom - rc.top,
                                 nullptr, nullptr, wc.hInstance, nullptr);
        SetWindowLongPtrA(w32.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&w32));
    }
#endif

    uint16_t fb[kDefaultW * kDefaultH] = {};
    std::vector<uint16_t> panel_fb(static_cast<size_t>(kWinW) * kPanelH, 0u);
    const uint64_t t_start = GetTickCount64();
    bool running = true;
    bool paused = false;
    uint32_t screenshot_idx = 0u;
    uint8_t last_theme = engine.state().view_cfg.theme;
    bool last_off_route = false;
    bool last_gps_lost = false;
    bool last_overspeed = false;
    bool last_has_signs = false;
    uint64_t last_headless_snap_ms = 0;
    uint32_t frame_count = 0u;
    int hover_btn = -1;
    int flash_btn = -1;
    uint64_t flash_until_ms = 0u;
    bool dragging_map = false;
    int drag_last_x = 0;
    int drag_last_y = 0;

    auto save_shot = [&](const char* tag) {
        char path[260];
        std::snprintf(path, sizeof(path), "%s/frame_%04u_%s.png",
                      cfg.screenshot_dir.c_str(), screenshot_idx++, tag);
        write_rgb565_png(path, fb, kDefaultW, kDefaultH, false);
        std::printf("Saved screenshot: %s\n", path);
    };

    auto trigger_btn = [&](BtnId id) {
        flash_btn = static_cast<int>(id);
        flash_until_ms = GetTickCount64() + 140u;
        switch (id) {
            case BTN_ZOOM_IN:   engine.zoom_in(); break;
            case BTN_ZOOM_OUT:  engine.zoom_out(); break;
            case BTN_ZOOM_AUTO: engine.set_auto_zoom(); break;
            case BTN_NORTH_UP:  engine.toggle_north_up(); break;
            case BTN_THEME:     engine.toggle_theme(); break;
            case BTN_MODE:      engine.cycle_screen_mode(); break;
            case BTN_RECENTER:  engine.recenter(); break;
            case BTN_SNAPSHOT:  save_shot("manual"); break;
            case BTN_PAN_LEFT:  engine.pan_screen(-25, 0); break;
            case BTN_PAN_UP:    engine.pan_screen(0, 25); break;
            case BTN_PAN_DOWN:  engine.pan_screen(0, -25); break;
            case BTN_PAN_RIGHT: engine.pan_screen(25, 0); break;
            case BTN_PAUSE:     paused = !paused; break;
            default: break;
        }
    };

    uint64_t last_loop_tick = t_start;
    uint32_t sim_ms = 0u;
    int lane_demo_idx = 0;
    int sign_demo_idx = 0;

    while (running) {
        const uint64_t now_tick = GetTickCount64();
        const uint64_t dt_tick = now_tick - last_loop_tick;
        last_loop_tick = now_tick;
        if (!paused) {
            sim_ms += static_cast<uint32_t>(dt_tick);
        }
        const uint32_t elapsed_ms = static_cast<uint32_t>(now_tick - t_start);
        if (cfg.max_seconds > 0u && elapsed_ms >= cfg.max_seconds * 1000u) {
            break;
        }

    auto cycle_lane_demo = [&]() {
        lane_demo_idx = (lane_demo_idx + 1) % 4;
        LaneInfoMsg lm{};
        if (lane_demo_idx == 1) {
            lm.count = 4u;
            lm.flags = LANE_FLAG_DIVIDER;
            lm.dist_m = 0u;
            lm.lanes[0] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO;
            lm.lanes[1] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO;
            lm.lanes[2] = LANE_DIR_STRAIGHT | LANE_RECOMMENDED;
            lm.lanes[3] = LANE_DIR_STRAIGHT | LANE_DIR_RIGHT | LANE_RECOMMENDED;
        } else if (lane_demo_idx == 2) {
            lm.count = 3u;
            lm.flags = LANE_FLAG_DIVIDER | LANE_FLAG_UPCOMING;
            lm.dist_m = 120u;
            lm.lanes[0] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO | LANE_BUS_BRT;
            lm.lanes[1] = LANE_DIR_STRAIGHT;
            lm.lanes[2] = LANE_DIR_STRAIGHT | LANE_DIR_RIGHT | LANE_RECOMMENDED;
        } else if (lane_demo_idx == 3) {
            lm.count = 5u;
            lm.flags = LANE_FLAG_DIVIDER;
            lm.dist_m = 0u;
            lm.lanes[0] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO;
            lm.lanes[1] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO;
            lm.lanes[2] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO;
            lm.lanes[3] = LANE_DIR_STRAIGHT | LANE_RECOMMENDED;
            lm.lanes[4] = LANE_DIR_STRAIGHT | LANE_DIR_RIGHT | LANE_RECOMMENDED;
        }
        engine.set_lane_info(lm);
    };

    auto cycle_sign_demo = [&]() {
        sign_demo_idx = (sign_demo_idx + 1) % 4;
        TrafficSignMsg ts{};
        if (sign_demo_idx == 1) {
            ts.speed_limit_kmh = 50u;
            ts.limit_flags = SIGN_LIMIT_RESIDENTIAL | SIGN_LIMIT_VERIFIED;
            ts.alert_count = 2u;
            ts.alerts[0] = TrafficSignAlert{SIGN_CAM_RED_LIGHT, 0u, 240u, 0xFFFFFFFFu};
            ts.alerts[1] = TrafficSignAlert{SIGN_ENTER_KDC, 50u, 130u, 0xFFFFFFFFu};
        } else if (sign_demo_idx == 2) {
            ts.speed_limit_kmh = 50u;
            ts.limit_flags = SIGN_LIMIT_RESIDENTIAL | SIGN_LIMIT_VERIFIED | SIGN_LIMIT_OVERSPEED;
            ts.alert_count = 2u;
            ts.alerts[0] = TrafficSignAlert{SIGN_CAM_SPEED, 50u, 180u, 0xFFFFFFFFu};
            ts.alerts[1] = TrafficSignAlert{SIGN_NO_MOTO_AHEAD, 0u, 90u, 0xFFFFFFFFu};
        } else if (sign_demo_idx == 3) {
            ts.speed_limit_kmh = 60u;
            ts.limit_flags = SIGN_LIMIT_VERIFIED;
            ts.alert_count = 2u;
            ts.alerts[0] = TrafficSignAlert{SIGN_RAILWAY, 0u, 200u, 0xFFFFFFFFu};
            ts.alerts[1] = TrafficSignAlert{SIGN_HAZARD_BUMP, 0u, 80u, 0xFFFFFFFFu};
        }
        engine.set_traffic_sign(ts);
    };

    auto handle_key = [&](int key) {
            if (key == 'T' || key == 't') trigger_btn(BTN_THEME);
            else if (key == 'M' || key == 'm') trigger_btn(BTN_MODE);
            else if (key == 'Z' || key == 'z' || key == '0') trigger_btn(BTN_ZOOM_AUTO);
            else if (key == '=' || key == '+') trigger_btn(BTN_ZOOM_IN);
            else if (key == '-' || key == '_') trigger_btn(BTN_ZOOM_OUT);
            else if (key == 'N' || key == 'n') trigger_btn(BTN_NORTH_UP);
            else if (key == 'C' || key == 'c') trigger_btn(BTN_RECENTER);
            else if (key == 'L' || key == 'l') cycle_lane_demo();
            else if (key == 'K' || key == 'k') cycle_sign_demo();
            else if (key == 'S' || key == 's') trigger_btn(BTN_SNAPSHOT);
            else if (key == ' ') trigger_btn(BTN_PAUSE);
        };

#ifdef MOTONAV_USE_SDL2
        if (!cfg.headless) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) {
                    running = false;
                } else if (ev.type == SDL_KEYDOWN) {
                    const SDL_Keycode sym = ev.key.keysym.sym;
                    if (sym == SDLK_ESCAPE) running = false;
                    else if (sym == SDLK_KP_PLUS || sym == SDLK_EQUALS || sym == SDLK_PLUS) trigger_btn(BTN_ZOOM_IN);
                    else if (sym == SDLK_KP_MINUS || sym == SDLK_MINUS) trigger_btn(BTN_ZOOM_OUT);
                    else if (sym == SDLK_UP) trigger_btn(BTN_PAN_UP);
                    else if (sym == SDLK_DOWN) trigger_btn(BTN_PAN_DOWN);
                    else if (sym == SDLK_LEFT) trigger_btn(BTN_PAN_LEFT);
                    else if (sym == SDLK_RIGHT) trigger_btn(BTN_PAN_RIGHT);
                    else handle_key(static_cast<int>(sym));
                } else if (ev.type == SDL_MOUSEMOTION) {
                    hover_btn = hit_bezel_button(ev.motion.x, ev.motion.y);
                    if (dragging_map && ev.motion.y < kLcdH) {
                        const int dx_px = ev.motion.x - drag_last_x;
                        const int dy_px = ev.motion.y - drag_last_y;
                        drag_last_x = ev.motion.x;
                        drag_last_y = ev.motion.y;
                        const int32_t vw = static_cast<int32_t>(engine.last_display_pose().view_width_m);
                        const int32_t m_right = (-dx_px * vw) / kLcdW;
                        const int32_t m_up = (dy_px * vw) / kLcdW;
                        if (m_right != 0 || m_up != 0) engine.pan_screen(m_right, m_up);
                    }
                } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                    const int idx = hit_bezel_button(ev.button.x, ev.button.y);
                    if (idx >= 0) {
                        trigger_btn(kBezelButtons[idx].id);
                    } else if (ev.button.y < kLcdH) {
                        dragging_map = true;
                        drag_last_x = ev.button.x;
                        drag_last_y = ev.button.y;
                    }
                } else if (ev.type == SDL_MOUSEBUTTONUP && ev.button.button == SDL_BUTTON_LEFT) {
                    dragging_map = false;
                } else if (ev.type == SDL_MOUSEWHEEL) {
                    if (ev.wheel.y > 0) trigger_btn(BTN_ZOOM_IN);
                    else if (ev.wheel.y < 0) trigger_btn(BTN_ZOOM_OUT);
                }
            }
        }
#else
        if (!cfg.headless) {
            MSG msg;
            while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
            if (!w32.running) running = false;
            if (w32.key_action != 0) {
                if (w32.key_action == VK_OEM_PLUS || w32.key_action == VK_ADD) trigger_btn(BTN_ZOOM_IN);
                else if (w32.key_action == VK_OEM_MINUS || w32.key_action == VK_SUBTRACT) trigger_btn(BTN_ZOOM_OUT);
                else if (w32.key_action == VK_UP) trigger_btn(BTN_PAN_UP);
                else if (w32.key_action == VK_DOWN) trigger_btn(BTN_PAN_DOWN);
                else if (w32.key_action == VK_LEFT) trigger_btn(BTN_PAN_LEFT);
                else if (w32.key_action == VK_RIGHT) trigger_btn(BTN_PAN_RIGHT);
                else handle_key(w32.key_action);
                w32.key_action = 0;
            }
            if (w32.mouse_click_x >= 0) {
                const int idx = hit_bezel_button(w32.mouse_click_x, w32.mouse_click_y);
                if (idx >= 0) trigger_btn(kBezelButtons[idx].id);
                w32.mouse_click_x = -1;
            }
            while (w32.mouse_wheel_delta >= 120) { trigger_btn(BTN_ZOOM_IN); w32.mouse_wheel_delta -= 120; }
            while (w32.mouse_wheel_delta <= -120) { trigger_btn(BTN_ZOOM_OUT); w32.mouse_wheel_delta += 120; }
        }
#endif

        if (!paused) {
            if (!cfg.usb_port.empty()) {
                if (usb_rx.poll(fb, kDefaultW, kDefaultH)) {
                    ++frame_count;
                }
            } else if (!cfg.replay_path.empty()) {
                // Fast replay paced by recorded active simulation time
                while (replay_idx < replay_chunks.size() && replay_chunks[replay_idx].t_ms <= sim_ms) {
                    const auto& c = replay_chunks[replay_idx++];
                    engine.ingest_rx_bytes(c.data.data(), c.data.size());
                    engine.process_rx(sim_ms);
                }
                engine.process_rx(sim_ms);
                if (replay_idx >= replay_chunks.size() && cfg.headless && cfg.max_seconds == 0u) {
                    static uint32_t done_ms = 0u;
                    if (done_ms == 0u) done_ms = sim_ms;
                    if (sim_ms - done_ms > 200u) running = false;
                }
            } else {
                if (tcp.poll_accept()) {
                    std::printf("Phone client connected\n");
                    engine.reset_link();
                    engine.queue_status();
                }
                uint8_t rx_tmp[1024];
                int r = 0;
                while ((r = tcp.recv_bytes(rx_tmp, sizeof(rx_tmp))) > 0) {
                    if (rec_file.is_open()) {
                        TraceRecordHdr rh{sim_ms, static_cast<uint32_t>(r)};
                        rec_file.write(reinterpret_cast<const char*>(&rh), sizeof(rh));
                        rec_file.write(reinterpret_cast<const char*>(rx_tmp), r);
                    }
                    engine.ingest_rx_bytes(rx_tmp, static_cast<size_t>(r));
                    engine.process_rx(sim_ms);
                }
                if (r < 0 && cfg.exit_on_disconnect) {
                    running = false;
                }
                engine.process_rx(sim_ms);
                uint8_t tx_tmp[256];
                const size_t tn = engine.pop_tx_bytes(tx_tmp, sizeof(tx_tmp));
                if (tn > 0u) tcp.send_bytes(tx_tmp, tn);
                tcp.flush_tx();
            }
        }

        // Keep rendering live even while paused so zoom / pan / North-Up / theme buttons respond immediately!
        static uint32_t render_ms = 0u;
        if (!paused) render_ms = sim_ms;
        if (cfg.usb_port.empty()) {
            const FrameScene& sc = engine.tick_and_prepare(render_ms);
            for (int y = 0; y < kDefaultH; y += kBandHeight) {
                engine.render_band(y, kBandHeight, fb + y * kDefaultW, false);
            }
            ++frame_count;

            if (cfg.headless || rec_file.is_open()) {
                if (sc.theme != last_theme) {
                    last_theme = sc.theme;
                    save_shot(sc.theme == 1u ? "sunlight" : "night");
                }
                if (sc.pose.off_route && !last_off_route) {
                    save_shot("off_route");
                }
                last_off_route = sc.pose.off_route;
                if (sc.pose.gps_lost && !last_gps_lost) {
                    save_shot("gps_lost");
                }
                last_gps_lost = sc.pose.gps_lost;
                const bool cur_ov = sc.has_traffic_sign && is_traffic_overspeed(sc.traffic_sign, sc.pose.speed_cmps);
                if (cur_ov && !last_overspeed) {
                    save_shot("overspeed_cam");
                }
                last_overspeed = cur_ov;
                const bool cur_hs = sc.has_traffic_sign && sc.traffic_sign.alert_count > 0u;
                if (cur_hs && !last_has_signs) {
                    save_shot("traffic_signs");
                }
                last_has_signs = cur_hs;
                if (sc.pose.valid && elapsed_ms - last_headless_snap_ms >= 3500u) {
                    last_headless_snap_ms = elapsed_ms;
                    save_shot(sc.theme == 1u ? "sunlight_periodic" : "night_periodic");
                }
            }
        }

#ifdef MOTONAV_USE_SDL2
        if (!cfg.headless && tex_lcd && tex_panel) {
            draw_bezel_panel(panel_fb.data(), engine, paused, hover_btn, flash_btn, GetTickCount64(), flash_until_ms);
            SDL_UpdateTexture(tex_lcd, nullptr, fb, kDefaultW * static_cast<int>(sizeof(uint16_t)));
            SDL_UpdateTexture(tex_panel, nullptr, panel_fb.data(), kWinW * static_cast<int>(sizeof(uint16_t)));
            SDL_Rect rc_lcd{0, 0, kLcdW, kLcdH};
            SDL_Rect rc_panel{0, kLcdH, kWinW, kPanelH};
            SDL_RenderClear(ren);
            SDL_RenderCopy(ren, tex_lcd, nullptr, &rc_lcd);
            SDL_RenderCopy(ren, tex_panel, nullptr, &rc_panel);
            SDL_RenderPresent(ren);
        } else {
            Sleep(16);
        }
#else
        if (!cfg.headless && w32.hwnd) {
            draw_bezel_panel(panel_fb.data(), engine, paused, hover_btn, flash_btn, GetTickCount64(), flash_until_ms);
            HDC hdc = GetDC(w32.hwnd);
            struct {
                BITMAPINFOHEADER bmiHeader;
                DWORD masks[3];
            } bmi{};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = kDefaultW;
            bmi.bmiHeader.biHeight = -kDefaultH;
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 16;
            bmi.bmiHeader.biCompression = BI_BITFIELDS;
            bmi.masks[0] = 0xF800u;
            bmi.masks[1] = 0x07E0u;
            bmi.masks[2] = 0x001Fu;
            StretchDIBits(hdc, 0, 0, kLcdW, kLcdH,
                          0, 0, kDefaultW, kDefaultH, fb,
                          reinterpret_cast<BITMAPINFO*>(&bmi), DIB_RGB_COLORS, SRCCOPY);
            bmi.bmiHeader.biWidth = kWinW;
            bmi.bmiHeader.biHeight = -kPanelH;
            StretchDIBits(hdc, 0, kLcdH, kWinW, kPanelH,
                          0, 0, kWinW, kPanelH, panel_fb.data(),
                          reinterpret_cast<BITMAPINFO*>(&bmi), DIB_RGB_COLORS, SRCCOPY);
            ReleaseDC(w32.hwnd, hdc);
        }
        Sleep(16);
#endif
    }

    if (cfg.headless && frame_count > 0u) {
        save_shot("final");
    }

#ifdef MOTONAV_USE_SDL2
    if (!cfg.headless) {
        if (tex_panel) SDL_DestroyTexture(tex_panel);
        if (tex_lcd) SDL_DestroyTexture(tex_lcd);
        if (ren) SDL_DestroyRenderer(ren);
        if (win) SDL_DestroyWindow(win);
        SDL_Quit();
    }
#endif

    std::printf("sim_pc exited: frames=%u, rx_ok=%u, rx_err=%u, dropped=%u\n",
                frame_count, engine.rx_msgs_ok(), engine.rx_msgs_err(), engine.rx_dropped_bytes());
    return 0;
}
