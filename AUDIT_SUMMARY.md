# MotoNav v2.1 — Dual-CLI Audit Summary (ChatGPT Astra + Claude Opus 5.5)

Tổng hợp các lỗi P0/P1 đã phát hiện trong [AUDIT_ASTRA.md](file:///f:/AI%20Coding/ev%20bike/moto_nav/AUDIT_ASTRA.md) (`gpt-6-astra`) và [AUDIT_OPUS.md](file:///f:/AI%20Coding/ev%20bike/moto_nav/AUDIT_OPUS.md) (`claude-opus-5-5`), trạng thái đã sửa, tệp thay đổi và bài test kiểm chứng hồi quy tương ứng.

## 1. Protocol & Core C++ (`protocol/`, `core/`)

| Hạng mục | Vấn đề gốc | Cách xử lý | Kiểm chứng |
| :--- | :--- | :--- | :--- |
| Chia ô tọa độ âm | `floor_div_512` tràn khi `x = INT32_MIN` | Ép `int64_t` trong [protocol_v2.hpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/protocol/protocol_v2.hpp) | `test_moto_nav.cpp` |
| Parser reset khi lỗi | `FrameStreamParser::reset()` thiếu đặt `state_ = READ_HDR` | Reset đầy đủ trạng thái parser trong `protocol_v2.hpp` | `test_audit_regressions()` (`test_moto_nav.cpp`) |
| Kiểm biên HELLO / Route | Chấp nhận `proto_ver != 2`, `cos_lat0_q15 == 0`, overflow tọa độ `i32` | Kiểm `proto_ver == 2`, `cos_lat0_q15 > 0 && <= 32768`, biên `[-60e6, 60e6]` bằng `int64_t` ở [protocol_v2.cpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/protocol/protocol_v2.cpp) | `test_audit_regressions()` |
| Fixed-math UB | `abs_i32(INT32_MIN)` UB, `isqrt32/64` tràn ở biên `MAX` | Bảo vệ dấu `INT32_MIN` và `(x >> 1) + (x & 1u)` trong [fixed_math.hpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/core/fixed_math.hpp) | `test_audit_regressions()` |
| Ring SPSC đẩy nửa gói | `SpscByteRing::push` ghi từng phần khi đầy gây vỡ khung | Kiểm `len > avail` trả về `0` nguyên khối trong [map_state.hpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/core/map_state.hpp) | `test_audit_regressions()` |
| Tile eviction & Route swap | Evict theo LRU đơn thuần có thể xóa ô ngay dưới xe; route `s` không cập nhật khi đổi `HELLO` | Đuổi ô xa nhất theo khoảng cách Chebyshev quanh `last_center_tx/ty`; 2-pass `ingest_route_chunk` zero-stack + `recompute_route_s()` ở [map_state.cpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/core/map_state.cpp) | `test_audit_regressions()` |
| DR mất GPS & TTL | Mất GPS vẫn ngoại suy vị trí cũ; mất kết nối không reset trạng thái parser | Khóa `disp_x_q4_/disp_y_q4_` khi `gps_lost`, expire biển/làn sau 15s, thêm `reset_link()`, giữ `screen_mode` với sentinel `0xFF` ở [dead_reckoning.cpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/core/dead_reckoning.cpp) và [moto_nav_engine.cpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/core/moto_nav_engine.cpp) | `test_audit_regressions()` |
| Renderer & HUD | Route bị ngốn hết đỉnh bởi đường nền; Mode 2 tên đường đè biển tốc độ; 8 làn kẹt chiều rộng | Dự trữ 512 đỉnh cho `ROUTE_MAIN`, cull X+Y ở [band_renderer.cpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/core/band_renderer.cpp); đặt tên đường `y=192`, `cell_w >= 16`, clip tốc độ `max_x=86` ở [hud_240x320.cpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/core/hud_240x320.cpp) | `test_moto_nav.cpp` + PNG kiểm tra |

## 2. Firmware ESP32-C3 / S3 (`firmware/`) & Trình giả lập PC (`sim_pc/`)

- **SPI DMA & LCD**: Thêm kiểm tra null + timeout `250 ms` cho semaphore `g_dma_done_sem`, đồng bộ cuối khung, nạp cấu hình `LCD_INVERT_COLOR` riêng C3 (`true`) vs S3 (`false`), bỏ bit `CAP_CAN` trên S3 trong [board_config.h](file:///f:/AI%20Coding/ev%20bike/moto_nav/firmware/include/board_config.h) & `main.cpp`.
- **NimBLE**: Đổi cờ chia sẻ sang `std::atomic`, chỉ báo `connected` chuẩn, phát `NOTIFY` khi đã subscribe và giới hạn kích thước gói theo `peerMTU - 3`, `cache_epoch` dùng `esp_random()`, áp dụng `VIEW_CFG.brightness` qua `ledcWrite`.
- **PC Simulator ([main_sim.cpp](file:///f:/AI%20Coding/ev%20bike/moto_nav/sim_pc/main_sim.cpp))**: Hàng đợi `tx_buf_` cho non-blocking `send()`, `engine.reset_link()` khi nhận client TCP mới, rút `lane_demo_idx`/`sign_demo_idx` ra ngoài `while(running)`, kiểm tra `rf.gcount()` khi phát trace, thoát ring `process_rx` ngay trong vòng đọc TCP.

## 3. Pipeline dữ liệu Python (`tools/`)

- **[build_tiles.py](file:///f:/AI%20Coding/ev%20bike/moto_nav/tools/build_tiles.py)**: Giải mã ZigZag `Node.id` non-dense & `lat_off/lon_off` signed 64-bit, tách chain way khi khuyết node ngoài bbox, giới hạn `<= 255` polyline trước `encode_tile_body`, chuyển mặc định `.mnav` v2 (raw DEFLATE tương thích Apple `COMPRESSION_ZLIB`).
- **[phone_sim.py](file:///f:/AI%20Coding/ev%20bike/moto_nav/tools/phone_sim.py)**: Sửa tính khoảng cách ngang (`lateral_m`) khi `t_raw < 0` cho `warn_ahead_m=100m`, tỉa `sent_tiles` theo cửa sổ 3×3, khôi phục timeout socket trước `sendall()`.
- **[bench_routing.py](file:///f:/AI%20Coding/ev%20bike/moto_nav/tools/bench_routing.py)**: Phân biệt rõ nhãn `LIVE`, `MIXED` và `OFFLINE SAMPLE`.

## 4. iOS Companion & Mobile TypeScript (`mobile_app/`)

- **[transport.ts](file:///f:/AI%20Coding/ev%20bike/moto_nav/mobile_app/src/transport.ts)**: Tách khung `240 B` cố định khỏi kích thước ghi MTU GATT, gửi tuần tự `activeMsg` với `write(): boolean` (chống đan xen `POSE` giữa chừng `TILE` gây hỏng mảnh), giới hạn `MAX_IN_FLIGHT_RELIABLE = 2`, ghi `sentAtMs` sau byte cuối, thêm `pruneSentTilesOutside()`, `resetSession()`, tự phát lại `HELLO`.
- **[nav_engine.ts](file:///f:/AI%20Coding/ev%20bike/moto_nav/mobile_app/src/nav_engine.ts)**: Khởi tạo `stopAnchorU` ở fix đầu tiên, hiển thị `SLOW` đúng tại `sPrevM`, tự phục hồi khỏi `offRoute` sau 3 fix bám tuyến chuẩn + retry reroute có cooldown.
- **[route_adapter.ts](file:///f:/AI%20Coding/ev%20bike/moto_nav/mobile_app/src/route_adapter.ts)**: Đặt `sTurnM` ở đầu step + chèn `MAN_ARRIVE` cuối tuyến, ưu tiên ghép polyline chi tiết từng step của Goong.
- **[signs_lanes.ts](file:///f:/AI%20Coding/ev%20bike/moto_nav/mobile_app/src/signs_lanes.ts)**: Sửa `tRaw < 0` ở `LaneDatabase.match`, đánh chỉ mục không gian ô 512 đơn vị cho `TrafficSignTracker` (duyệt 53.220 vùng Hà Nội `< 0,25 ms/lần`), chọn biển tốc độ gần nhất cùng hướng xe.
- **[MotoNavNativeModule.swift](file:///f:/AI%20Coding/ev%20bike/moto_nav/mobile_app/modules/motonav-native/ios/MotoNavNativeModule.swift)** & **[App.tsx](file:///f:/AI%20Coding/ev%20bike/moto_nav/mobile_app/App.tsx)**: Hàng đợi nối tiếp `ioQueue`, khóa `NSLock` + kiểm biên `MnavMappedReader`, BLE chỉ báo `connected` sau `didUpdateNotificationStateFor`, xử lý `didFailToConnect`/`didModifyServices`/lưu UUID BLE, lọc GPS cache > 5s, cô lập `NWConnection` theo từng phiên, gửi trượt chunk tuyến `<= 700` đỉnh + `MANEUVER` sống + reroute + ghim biển báo trực tiếp.
