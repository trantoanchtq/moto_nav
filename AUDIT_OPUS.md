# Audit MotoNav v2.1: protocol, core C++, firmware ESP32, simulator/tools và app iOS

Tôi chỉ đọc code, không sửa file nào và cũng không ghi báo cáo ra file. Tôi không chạy được build hay test vì Bash và PowerShell bị chặn trong phiên này. Mọi kết luận dưới đây đều lấy từ việc đọc code. Những chỗ còn phụ thuộc phần cứng hoặc tài liệu bên ngoài, tôi ghi rõ là **"cần đo/xác minh"**.

---

## 1. Tóm tắt

**Điểm mạnh**
- Protocol v2 giống hệt nhau ở ba nơi: C++ (`protocol_v2.cpp`), Python (`tools/protocol_v2.py`) và TS (`mobile_app/src/protocol_v2.ts`). Cả ba cùng dùng CRC16/CCITT-FALSE, cùng quy tắc `requires_crc16`, có golden vectors.
- `ByteReader`/`ByteWriter` kiểm tra biên đúng cách. `decode_*` kiểm tra độ dài chính xác.
- `MapState::ingest_tile` kiểm tra toàn bộ cấu trúc tile trước khi ghi vào slot, nên tile hỏng không thể ghi đè dữ liệu đang tốt.
- Engine không cấp phát heap sau khi boot. `SpscByteRing` dùng acquire/release đúng.
- Renderer vẽ theo band, capsule có AA giải tích. HUD tiếng Việt có font 4bpp.
- State machine snap/heading (`nav_engine.ts`) được thiết kế kỹ: hysteresis, cửa sổ snap đơn điệu, không dùng compass.

**Mức sẵn sàng**
- Lớp protocol, core và sim đủ tốt để chạy thử trên bàn.
- **Chưa sẵn sàng đi xe thật.** Đường dữ liệu iPhone → ESP có 7 lỗi P0. Hệ quả: bản đồ trắng quanh xe, icon xe đứng yên hoặc trễ hàng trăm mét, mũi tên rẽ sai hoặc đứng yên, banner "LỆCH TUYẾN" hiện vĩnh viễn, và handshake BLE bị mất.
- Nhiều lỗi bị che vì mọi test đều chạy với vĩ độ HCMC (10.785°) qua TCP. Trong khi đó mục tiêu thật là Hà Nội qua BLE.

---

## 2. P0 — Nghiêm trọng

### P0-1. Cache tile trên ESP xóa nhầm chính tile xe đang đứng → bản đồ trắng và không bao giờ được gửi lại
- **Vị trí:** `core/map_state.cpp:93-119`, `mobile_app/App.tsx:209-232`, `mobile_app/src/transport.ts:161-166` (lỗi tương tự ở `tools/phone_sim.py:697-706`).
- **Nguyên nhân:**
  - `lru_tick` chỉ được gán khi tile được nạp vào (`tiles[target].lru_tick = ++lru_counter`). `find_tile` và lúc render không cập nhật nó. Vì vậy "LRU" thực chất là xóa tile nạp vào sớm nhất (FIFO).
  - Phone gửi 3×3 tile theo thứ tự cột `dx=-1` trước, sau đó còn gửi thêm tile dọc hành lang tuyến (`tilesAlongCorridor`: phía trước 600 m, phía sau 150 m).
  - `sentTiles` không bao giờ bị thu hẹp. Phone cũng bỏ qua `tile_slots=9` trong STATUS.
- **Tác động:**
  - Khi chạy về phía tây: 3 tile mới đẩy ra 3 tile cũ nhất, chính là **cột giữa mới, nơi xe đang đứng**. Chạy về phía bắc hoặc nam: mất các tile hàng xóm phía tây. Chỉ đi về phía đông là đúng.
  - Khi có tuyến, các tile hành lang lấp hết 9 slot và đẩy toàn bộ 3×3 quanh xe ra ngoài.
  - Phone tin là đã gửi rồi nên không gửi lại. Kết quả là bản đồ trắng quanh xe cho tới khi kết nối lại.
- **Sửa tối thiểu:**
  - ESP: trong `ingest_tile`, chọn slot cần xóa là tile **xa tile tâm camera nhất** theo khoảng cách Chebyshev. Lưu `last_center_tx/ty` vào `MapState`, cập nhật trong `tick_and_prepare`.
  - Phone: khi tile tâm thay đổi, xóa khỏi `sentTiles` mọi key nằm ngoài 3×3. Bỏ hẳn phần prefetch hành lang, vì 9 slot = 3×3 nên không còn chỗ cho tile hành lang.

### P0-2. Tuyến bị cắt còn 200 điểm và không gửi tiếp → icon xe "đóng băng" ở cuối đoạn tuyến
- **Vị trí:** `App.tsx:394` (`pts: geom.ptsU.slice(0, 200)`), `core/dead_reckoning.cpp:110-124`, `core/map_state.cpp:167-173`.
- **Nguyên nhân:**
  - Khi trạng thái là `snapped && has_route && route.valid`, vị trí hiển thị lấy hoàn toàn từ `route.sample_at_s(s)` và bỏ qua `pose.x/y`.
  - Nếu `s` vượt quá đỉnh cuối thì hàm trả về chính đỉnh cuối.
  - Không có code nào gửi cửa sổ tuyến tiếp theo.
- **Tác động:** Với tuyến dài vài km (polyline HIGH_QUALITY có hàng nghìn điểm), khi xe đi qua điểm thứ 200, icon đứng yên dù phone vẫn gửi pose.
- **Sửa tối thiểu:** ESP đã hỗ trợ sẵn `s0_dm`. Phone chỉ cần gửi một cửa sổ khoảng 700 điểm (nhỏ hơn `route_cap=768`) bắt đầu từ `sCur−100 m`, với `s0Dm` bằng s của đỉnh đầu cửa sổ. Gửi lại cửa sổ mới khi `sCur` còn cách cuối cửa sổ dưới 300 m.

### P0-3. MANEUVER chỉ gửi đúng một lần, và mỗi lệnh rẽ bị đặt trễ một bước
- **Vị trí:**
  - `App.tsx:395-406`: đây là chỗ duy nhất gọi `sendManeuver`. `processFixAndStream` không gửi maneuver.
  - `src/route_adapter.ts:224-233`: `sCursor += st.distanceM` chạy **trước** khi push maneuver.
- **Nguyên nhân:**
  - Maneuver của step *i* trong Goong/Google là hành động ở **đầu** step đó, nhưng code đặt nó ở **cuối** step.
  - ESP giữ nguyên maneuver đầu tiên suốt chuyến.
- **Tác động:**
  - `dist_to_turn` đếm về 0 ở khúc rẽ đầu tiên, sau đó hiện "0 m" với mũi tên cũ cho tới hết chuyến.
  - Ngay cả lệnh rẽ đầu tiên cũng sai: mũi tên ở mỗi ngã rẽ là lệnh của ngã rẽ kế tiếp.
  - `phone_sim.py:719-720` có gửi maneuver mỗi fix, nên sim không phát hiện được lỗi này.
- **Sửa tối thiểu:**
  - Trong `processFixAndStream`: `const m = route.activeManeuver(est.sM ?? 0)`, gửi `sendManeuver` khi `m` khác lần gửi trước.
  - Trong `toRouteGeometry`: push maneuver với `sTurnM = sCursor` **trước** khi cộng `distanceM`. Thêm `MAN_ARRIVE` tại `totalM`.

### P0-4. Trạng thái `offRoute` bị chốt vĩnh viễn và không có tính lại tuyến → banner "LỆCH TUYẾN – TÍNH LẠI" hiện mãi
- **Vị trí:** `src/nav_engine.ts:364-389`. `offRoute` chỉ được xóa trong `setRoute`, ở `:242`. `App.tsx` không xử lý `rerouteTriggered` ở đâu cả. Banner có ưu tiên cao nhất tại `core/hud_240x320.cpp:471-474`.
- **Tác động:** Chỉ cần đi lệch một lần, ví dụ vào nhầm hẻm song song, là banner đỏ chiếm phần đầu bản đồ suốt phần còn lại của chuyến. Không có tuyến mới.
- **Sửa tối thiểu:**
  - App: khi `est.rerouteTriggered`, gọi lại fetch tuyến từ vị trí hiện tại, rồi `navMachine.setRoute` và gửi route/maneuver. Nếu fetch lỗi thì gọi `markRerouteFailed()`.
  - Nav engine: xóa `offRoute` khi `snapped && rawDM ≤ dThresh` trong 3 fix liên tiếp.

### P0-5. Handshake BLE gửi đi trước khi GATT sẵn sàng → HELLO, VIEW_CFG, route bị bỏ âm thầm
- **Vị trí:**
  - `MotoNavNativeModule.swift:382-385`: phát `"connected"` ngay tại `didConnect`, khi chưa discover và chưa subscribe.
  - `App.tsx:292-294`: nhận event này và chạy `onConnectedNow`.
  - `Swift:226-231`: `bleWriteBase64` trả `false` vì `rxChar == nil`.
  - `transport.ts:189-193`: `flush()` bỏ qua giá trị trả về; frame đã bị `shift()` khỏi queue.
- **Tác động:**
  - HELLO không thuộc loại reliable (không có trong `pending`), nên mất vĩnh viễn. ESP giữ `cos_lat0_q15 = 32189` (HCMC). Giá trị này còn được `run_boot_benchmark` gán sẵn với `has_hello=true`, ở `firmware/src/main.cpp:252-253`.
  - Ở Hà Nội, `cos(21°)` tương ứng khoảng 30586. ESP tính s của đỉnh route (`map_state.cpp:132`) lớn hơn 5,2%. Hàm `sample_at_s(s_phone)` vì thế đặt **icon tụt lại khoảng 5% quãng đường đã đi**, tức khoảng 100 m sau 2 km.
  - Tương tự với TCP: nếu ROUTE_CHUNK nằm trong `hiQueue` trước HELLO (người dùng bấm "Dẫn đường" trước khi kết nối), route được nạp bằng cos sai và không bao giờ tính lại.
  - Test HCMC che lỗi này vì cos mặc định trùng với cos thật.
- **Sửa tối thiểu:**
  - Swift: chỉ phát `connected` trong `peripheral(_:didUpdateNotificationStateFor:)` khi đã có đủ `rxChar` và `txChar`.
  - `TransportLink.write` trả `boolean`. Khi trả `false` thì `unshift` frame lại vào queue và dừng flush.
  - HELLO phải được gửi lại cho tới khi nhận được STATUS, và luôn đứng đầu queue.
  - ESP: tính lại `s_dm` của route khi nhận HELLO.

### P0-6. Không có điều khiển luồng đầu-cuối → ring RX 8 KiB tràn, parser lệch khung, retry tự khuếch đại
- **Vị trí:**
  - `sim_pc/main_sim.cpp:711-718`: rút hết socket vào ring rồi mới gọi `process_rx`.
  - `core/map_state.hpp:31-41`: push từng phần, cắt đuôi.
  - `App.tsx:106-107`: TCP luôn báo `canSend=true`.
  - `transport.ts:130,200`: `sentAtMs` tính từ lúc enqueue chứ không phải lúc gửi thật; `poll` vẫn retry khi đang mất kết nối.
- **Tác động:**
  - App qua TCP xả 9 tile cộng tile hành lang, khoảng 100 KB một lần. Sim nhận 8 KB, phần còn lại bị bỏ, dẫn đến lỗi CRC.
  - Trên ESP qua BLE: nếu một vòng `loop()` mất trên ~85 ms (render + `vTaskDelay(30)`) thì ring cũng tràn — **cần đo**.
  - Khi push cắt giữa một frame, header của lần ghi sau bị đọc như payload, khiến parser lệch khung kéo dài.
  - Tile còn nằm trong queue quá 500 ms bị coi là timeout và enqueue lại. Hàng đợi phình lên và càng làm tràn ring.
- **Sửa tối thiểu:**
  - (a) Sim: gọi `engine.process_rx()` ngay sau mỗi `ingest_rx_bytes` trong vòng `recv`.
  - (b) `SpscByteRing::push`: chỉ nhận nếu đủ chỗ cho toàn bộ (`if (len > avail) { dropped += len; return 0; }`).
  - (c) `transport.ts`: cho phép tối đa 2 message reliable chưa được ACK. Đặt `sentAtMs` khi frame cuối đã được ghi. Không retry khi `!isConnected()`.

### P0-7. `splitFrames` ném exception khi MTU nhỏ → tile bị đánh dấu "đã gửi" nhưng thật ra chưa gửi
- **Vị trí:** `transport.ts:110-118` (`fragCap = maxWriteLen−4`), `protocol_v2.ts:864-865` (throw khi vượt 16 fragment), `transport.ts:164` (`sentTiles.add` chạy **trước** `enqueueMessage`).
- **Tác động:**
  - Trước khi trao đổi MTU, `maximumWriteValueLength` bằng 20. Khi đó fragCap = 16 và mọi body lớn hơn 254 B đều ném lỗi.
  - Với MTU 185, giới hạn là khoảng 2846 B, trong khi tile dày tới 3838 B.
  - Exception thoát khỏi listener `onLocationFix`, làm bỏ qua phần lane, sign và trip của fix đó. Tile bị kẹt trong `sentTiles` mãi.
- **Sửa tối thiểu:** Luôn đóng khung với payload 240 B, đúng như thiết kế protocol. Trong `flush()`, chia **dòng byte** đã đóng khung theo `maxWriteLen` cho mỗi lần ghi. Parser ESP xử lý dạng stream nên chấp nhận được (comment ở `protocol_v2.hpp:313`).

---

## 3. P1 — Cao

| # | Vị trí | Nguyên nhân đã xác minh | Tác động | Sửa tối thiểu |
|---|---|---|---|---|
| P1-1 | `core/map_state.cpp:124` | `PointI32 tmp[768]` là 6144 B trên stack, nằm trong chuỗi `loop → process_rx(chunk[256]) → feed → on_message`. Loop task Arduino mặc định 8 KiB. | **Rủi ro** tràn stack ngay khi nhận ROUTE_CHUNK trên C3 (cần đo `uxTaskGetStackHighWaterMark`). | Khai báo `static PointI32 tmp[...]` (chỉ có một consumer) hoặc chuyển thành member của engine. |
| P1-2 | `firmware/src/main.cpp:137`, `:325-331`; `moto_nav_engine.cpp:32-49` | `queue_status()` gọi từ task NimBLE (`onConnect`) trong khi `loop` cũng ghi `tx_buf_`/`tx_seq_`: hai producer, không khóa. `pop_tx_bytes` chạy khi chưa có subscriber nên `notify()` return và byte mất. Pop tới 240 B nhưng `notify` cắt theo `peerMTU−3`. | STATUS lúc connect luôn mất. Frame TX có thể hỏng hoặc bị cắt đuôi, làm lệch parser phía phone. | Bỏ `queue_status()` trong `onConnect`, đặt cờ `volatile` cho `loop` xử lý. Chỉ pop khi `g_tx_char->getSubscribedCount()>0`. Giới hạn kích thước theo `getPeerMTU(conn)-3`. |
| P1-3 | `main.cpp:139-147`; `main_sim.cpp:236-247`, `705-708` | Khi disconnect/reconnect không reset `FrameStreamParser` và route/maneuver cũ. | Fragment dở dang từ phiên trước nuốt mất HELLO của phiên mới. Overlay cũ vẫn hiện. | `onDisconnect` đặt cờ, `loop` gọi `parser_.reset()` (thêm `engine.reset_link()`). Sim làm tương tự trong `poll_accept`. |
| P1-4 | `main.cpp:249-283`, `300` | `run_boot_benchmark` ghi pose giả (HCMC), `has_trip`, `has_hello` vào state thật và không dọn lại. | Sau khi boot, ESP hiện bản đồ ở toạ độ giả kèm "MẤT ĐỊNH VỊ GPS" thay vì "Chờ iPhone". cos sai (xem P0-5). | Gọi lại `g_engine.init(...)` sau benchmark. |
| P1-5 | `core/band_renderer.cpp:294-295` | Mỗi đỉnh bị kẹp riêng x/y vào ±32000 Q4 (±2000 px). | Đoạn route dài (vài km, ít đỉnh) hoặc tile ở zoom 60/85 m bị **lệch góc** khi vẽ. | Clip từng đoạn bằng Liang–Barsky theo khung bảo vệ trong không gian int64 trước khi lượng tử về int16. |
| P1-6 | `band_renderer.cpp:338-339`, `422-464` | Tile chiếm ngân sách `kMaxProjVerts` trước. Route bị lấy mẫu thưa, hoặc không vẽ nếu `avail<2`. | Ở khu dày và zoom rộng, tuyến cắt góc hoặc biến mất. | Dành sẵn `route.count+1` đỉnh trước khi chiếu tile, hoặc chỉ chiếu đoạn route quanh `s_cur`. |
| P1-7 | `MotoNavNativeModule.swift:217-234` (central dùng `queue: .main`, `:199`) | `bleCanWrite`, `bleWriteBase64`, `bleMaxWriteLen` chạy trên JS thread, đụng `CBPeripheral` ngoài queue của central. | Race theo tài liệu CoreBluetooth; crash hoặc ghi bị mất không thể tái hiện. | Đưa hàng đợi ghi vào native: JS đẩy frame, native xả trong `peripheralIsReady` trên main queue. |
| P1-8 | Swift `:192-205`, `:368-373`, `:387-394` | Central chỉ được tạo khi người dùng bấm nút, nên restore identifier vô dụng khi iOS relaunch app. `poweredOff` không reset `rxChar`/`connected`. Không có `didFailToConnect` và `didModifyServices`. | Không tự nối lại ở nền. JS vẫn tin là đang connected. | Tạo central ngay khi module khởi tạo, nếu có id đã lưu. `handleBleState` khác `poweredOn` thì phát `"reconnecting"`. Sau restore gọi lại `discoverServices`. |
| P1-9 | `App.tsx:354-362`; Swift `:182-190` | `stopLocation()` không bao giờ được gọi. Bấm "Ngắt kết nối" nhưng GPS `BestForNavigation` vẫn chạy nền. Không có `locationManagerDidChangeAuthorization`. | Hao pin iPhone. Không phản hồi khi người dùng từ chối quyền vị trí. | Gọi `stopLocation()` khi ngắt kết nối hoặc dừng tuyến. Phát event trạng thái quyền. |
| P1-10 | `main.cpp:290`, `303-365` | `PIN_ACC_SENSE` chỉ được `pinMode`, không bao giờ được đọc. Render toàn tốc, đèn nền 80% liên tục. | Tắt khoá xe mà ESP vẫn chạy, rút pin xe. | Đọc ACC: tắt ACC quá 30 s thì tắt đèn nền, `esp_light_sleep` hoặc deep sleep đánh thức bằng GPIO. |
| P1-11 | `tools/build_tiles.py:465-479`; `tools/protocol_v2.py:234` | Khi vượt ngân sách, vòng drop tiếp tục xoá cả class 1–3 (ngắn trước) khi còn hơn 4 poly; vẫn vượt thì **bỏ cả tile** mà không log. `struct.pack("<iiBB")` ném `struct.error` nếu tile có hơn 255 poly. | Mất đường chính hoặc thủng cả ô 256 m. Build crash với dữ liệu Hà Nội dày. | Sort theo `(road_class, len)`. Thử DP với `eps` lớn hơn trước khi drop. Giới hạn 255 poly. In cảnh báo khi drop. |
| P1-12 | `src/signs_lanes.ts:257-271`, `280-314` | Giới hạn tốc độ lấy vùng đầu tiên cách dưới 25 m, không kiểm hướng. Alert: duyệt mọi alert và gọi `findSnapCandidates` (O(n) trên toàn route) mỗi fix. | Sai biển tốc độ ở ngã tư. Tốn CPU và pin ở nền theo O(alerts × route). | Lọc bbox (≤450 m) trước khi snap. Chọn vùng gần nhất và có hướng phù hợp. |
| P1-13 | `signs_lanes.ts:326-343`; `App.tsx:428-435` | `UserPinStore` chỉ nằm trong RAM, không lưu và không export. | Biển báo người dùng ghim ngoài đường mất khi app bị kill. | Lưu file JSON (`expo-file-system`) mỗi lần thêm, kèm nút export. |
| P1-14 | `route_adapter.ts:114` | Dùng `overview_polyline` của Goong, vốn là hình học đã đơn giản hoá. Tham số `vehicle=motorcycle` và endpoint `/v2/direction` **cần đối chiếu tài liệu Goong**. | Snap sai trong hẻm. Nếu tham số không hợp lệ, có thể bị định tuyến kiểu ô tô. | Ghép polyline của từng step. Kiểm tra tham số vehicle với tài liệu Goong. |
| P1-15 | `firmware/platformio.ini:36-40`; `main.cpp:208`; `hud_240x320.cpp` (toạ độ cố định) | Board `esp32-s3-devkitc-1` mặc định flash 8 MB, nhưng `partitions_16mb_s3.csv` cần 16 MB và thiếu `board_upload.flash_size`. Panel AMOLED 466 lại khởi tạo bằng `esp_lcd_new_panel_st7789`. | S3 nhiều khả năng không boot ("exceeds flash size") hoặc màn hình đen. HUD góc bị cắt nếu panel tròn. | Thêm `board_upload.flash_size = 16MB`. Dùng driver panel đúng (CO5300/SH8601 QSPI). Thêm layout an toàn cho màn tròn. |
| P1-16 | `main.cpp:208-213` | Không gọi `esp_lcd_panel_invert_color`. Phần lớn module ST7789 IPS cần `true`. | Màu bị đảo trên thiết bị thật (phụ thuộc panel, **cần kiểm tra**). | Thêm `esp_lcd_panel_invert_color(g_panel, true)` qua macro trong `board_config.h`. |
| P1-17 | `.github/workflows/build-ios-dev-client.yml:64,73,95` | `npm install` không có lockfile (repo không có `package-lock.json`). `prebuild --clean` + `pod install --repo-update` không có `Podfile.lock`. | Build CI không tái lập được; dependency trôi giữa các lần chạy. | Commit `package-lock.json` và dùng `npm ci`. Cache Pods, cố định phiên bản CocoaPods. |

---

## 4. P2 — Trung bình/Thấp

- `core/map_state.cpp:192-193`: làm tròn số âm sai: `(v−2048)>>12` là floor nên lệch −1 đơn vị (0,5 m). Dùng `(v+2048)>>12` cho mọi dấu.
- `sim_pc/main_sim.cpp:543,575`: `lane_demo_idx`/`sign_demo_idx` khai báo bên trong `while` nên phím L/K luôn ra demo 1. Chuyển ra ngoài vòng lặp.
- `main_sim.cpp:265-268`: `send()` không xử lý gửi một phần hay `WSAEWOULDBLOCK`.
- `hud_240x320.cpp:418-426`: ở mode 2, biển tốc độ (tâm (26,228), r=19) đè lên 2–3 ký tự đầu của tên đường (baseline 224, x=12).
- `hud_240x320.cpp:183-188`: 8 làn kèm nhãn khoảng cách thì làn cuối tràn mép phải vài px. Tên đường không có dấu "…".
- `moto_nav_engine.cpp:298-301` vs `App.tsx:264`: chế độ màn hình đổi bằng nút trên ESP bị TRIP_CLOCK (`screenMode:1`) ghi đè sau khoảng 1 s. Ngoài ra app không bao giờ gửi `screenMode=3` (đã đến nơi).
- `main.cpp:107-117`, `board_config.h:26`: C3 một nút không có cách bật north-up hay đổi chế độ màn hình. GPIO9 là chân strapping: giữ nút khi bật khoá xe sẽ vào download mode.
- `main.cpp:291-293`: bỏ qua `view_cfg.brightness`. `ledcSetup`/`ledcAttachPin` chỉ có ở Arduino-ESP32 2.x, sẽ gãy nếu chuyển sang pioarduino 3.x như comment trong `platformio.ini`.
- `main.cpp:295`: `cache_epoch` lấy từ `esp_timer` lúc boot nên gần như giống nhau mỗi lần. Dùng `esp_random()`.
- `main.cpp:318-321`, `349-360`: USB mirror không có độ dài/CRC (`AA55` có thể xuất hiện trong pixel). Bất kỳ byte `'M'` nào cũng bật/tắt mirror. `Serial.write` chặn render.
- `main.cpp:336-362`: S3 có 15 band (số lẻ) nên band 0 của frame sau ghi vào `buf0` khi DMA band 14 có thể chưa xong. Hiện được che bởi `vTaskDelay(30)`. Nên take semaphore ở cuối frame.
- `main.cpp:230-231`: GATT không yêu cầu mã hoá/bonding, người lạ có thể giả lệnh rẽ hoặc camera. `handleBleDiscover` (Swift `:375-380`) kết nối với MotoNav đầu tiên tìm thấy, nên lưu `peripheral.identifier`.
- `moto_nav_engine.cpp:173-194`: TRAFFIC_SIGN, LANE_INFO, MANEUVER không có timeout khi mất link, nên cảnh báo cũ vẫn hiện.
- `dead_reckoning.cpp:80`: bỏ qua `pose.t_ms`; độ trễ BLE/xử lý (khoảng 0,2 s, tức 2–3 m ở 40 km/h) không được bù.
- `transport.ts:232-235`: STATUS đầu tiên xoá `tileQueue` nhưng `pending` vẫn còn, dẫn tới gửi trùng tile lúc khởi động.
- `build_tiles.py:251-252`: `Node.id` là `sint64` nhưng không giải zigzag. `:757-759`: node ngoài bbox bị bỏ, tạo đoạn nối tắt giả.
- Swift `:28-30`, `:41`: `MnavMappedReader` không kiểm `indexOffset + tileCount*16 ≤ count`, file hỏng sẽ trap. Swift `:241-243`, `:310-320`: event của `NWConnection` cũ không được lọc theo identity.
- Swift `:346-357`: không lọc fix cache cũ (`timestamp` quá 5 s) khi khởi động.
- `bench_routing.py:386-397`: khi chỉ có một key, báo cáo "LIVE" trộn dữ liệu giả với dữ liệu thật.
- `protocol_v2.ts:84`: `new TextDecoder` ở top-level phụ thuộc polyfill của Expo SDK 52 trên Hermes, **cần xác minh trên máy**.
- `board_config.h:41`: S3 báo `CAP_CAN` trong STATUS nhưng chưa có code CAN.

---

## 5. Cải tiến theo thứ tự hiệu quả trên công sức

1. **Sửa cache tile (P0-1):** ESP xoá tile xa camera nhất; phone thu hẹp `sentTiles` về 3×3 và bỏ prefetch hành lang. Khoảng 20 dòng, xoá lỗi bản đồ trắng.
2. **Làm lại đường ghi của transport (P0-5, P0-7):** đóng khung cố định 240 B, chia ghi theo `maxWriteLen`, `write()` trả bool kèm requeue, chỉ báo `connected` sau khi đã subscribe notify, HELLO reliable và luôn đứng đầu queue.
3. **Maneuver (P0-3):** gửi theo `activeManeuver` mỗi fix và sửa lỗi lệch một bước trong `toRouteGeometry`.
4. **Cửa sổ route trượt (P0-2):** dùng `s0Dm` mà ESP đã hỗ trợ sẵn.
5. **Off-route (P0-4):** tự xoá cờ khi đã snap lại, và gọi tính lại tuyến.
6. **Điều khiển luồng (P0-6):** cửa sổ ACK tối đa 2 message, ring nhận đủ hoặc bỏ cả gói, sim xả RX trong vòng `recv`.
7. **Dọn firmware:** `init()` lại sau benchmark, reset parser khi disconnect, kiểm subscriber và MTU khi TX, dùng `static tmp` (P1-1 đến P1-4).
8. **Pin:** `stopLocation` khi ngắt kết nối; ESP ngủ theo ACC (P1-9, P1-10).
9. **Renderer:** clip đoạn thẳng và dành sẵn ngân sách đỉnh cho route (P1-5, P1-6).
10. **CI:** lockfile, `npm ci`, cache Pods (P1-17). Thêm một kịch bản test **vĩ độ Hà Nội qua BLE**, vì đó là điều kiện làm lộ ra P0-5, khác với các test HCMC/TCP hiện tại.

Các thay đổi cần đo trên thiết bị trước khi chốt: stack high-water trên C3 khi nhận route, thời gian một vòng `loop()` khi có burst tile qua BLE, MTU thực tế iPhone đàm phán được, và có cần đảo màu panel ST7789 hay không.