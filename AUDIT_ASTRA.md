## Tóm tắt điều hành

**MotoNav v2.1 hiện phù hợp để phát triển và thử nghiệm có giám sát; chưa sẵn sàng làm thiết bị dẫn đường dùng thực tế trên xe.** Các điểm chặn chính là truyền BLE không bảo toàn message, handshake diễn ra quá sớm, tuyến không được cập nhật sau chunk đầu, và một số đường dẫn lỗi có thể gây crash hoặc treo.

Điểm mạnh đã thấy trong mã:

- Core sử dụng buffer tĩnh, giới hạn kích thước message và kiểm tra cấu trúc tile khá rõ.
- `SpscByteRing` dùng acquire/release phù hợp với mô hình một producer, một consumer.
- Renderer kiểm tra sức chứa `kMaxProjVerts`/`kMaxDrawPolys`; chưa thấy đường ghi vượt các mảng này với tile hợp lệ. Vấn đề chính là **mất tuyến khi hết ngân sách**, không phải buffer overflow.
- Capsule AA, glyph và icon có clipping theo band. Chưa xác định lỗi độc lập trong CRC16 hoặc thao tác little-endian cơ bản.
- Phân vùng C3 trong `partitions_4mb_ota.csv` không chồng lấn và kết thúc đúng mốc 4 MiB.

**Kiểm chứng:** bộ TypeScript hiện có vượt qua **145 assertion**. Các kiểm tra bổ sung chạy trực tiếp trên module thật, hoàn toàn trong bộ nhớ, đã tái hiện lỗi fragment, MTU, retry, khởi hành chậm, reroute, cảnh báo làn và parser/tile builder Python. Những kết luận về Swift, DMA và callback firmware là từ đọc mã; chưa chạy trên iPhone/ESP32 thật hay thực hiện build native mới.

Không chỉnh sửa file. Báo cáo đánh giá working tree hiện tại, bao gồm các thay đổi có sẵn.

## P0 (Critical — crash, memory corruption, hang, broken real-device UX, wrong wire data)

### P0-01 — Scheduler xen message khác vào giữa các fragment, phá reassembly

**Vị trí:** [mobile_app/src/transport.ts:184](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/transport.ts:184>), [protocol/protocol_v2.cpp:409](<F:/AI Coding/ev bike/moto_nav/protocol/protocol_v2.cpp:409>).

- **Nguyên nhân:** `flush()` chọn lại `hiQueue` trước từng frame. Khi BLE tạm hết credit giữa một TILE, POSE mới được gửi trước các fragment TILE còn lại. Parser chỉ có một assembly; bất kỳ `frag_idx == 0` nào cũng thay thế assembly đang dở.
- **Tác động:** bản đồ mất tile và retry liên tục trong lúc GPS vẫn cập nhật. Đã tái hiện thứ tự `TILE[0] → POSE[0] → TILE[1] → TILE[2]`; hai fragment TILE cuối bị `ACK_BAD`.
- **Sửa tối thiểu:** giữ một `activeMessage` cho đến khi gửi hết fragment; chỉ áp dụng ưu tiên/coalesce tại ranh giới message. Không loại bỏ phần còn lại của POSE đã bắt đầu gửi.

### P0-02 — BLE báo “connected” trước khi có characteristic và subscription

**Vị trí:** [MotoNavNativeModule.swift:382](<F:/AI Coding/ev bike/moto_nav/mobile_app/modules/motonav-native/ios/MotoNavNativeModule.swift:382>), [mobile_app/App.tsx:279](<F:/AI Coding/ev bike/moto_nav/mobile_app/App.tsx:279>), `mobile_app/App.tsx:111`.

- **Nguyên nhân:** `handleBleConnect()` phát `connected` trước `discoverServices()`. React lập tức gửi HELLO/bootstrap. `bleCanWrite()` không kiểm tra `rxChar`; `bleWriteBase64()` có thể trả `false`, nhưng bridge bỏ qua kết quả và scheduler đã lấy frame khỏi queue. `onBleReady` chỉ gọi `flush()`, không khôi phục handshake đã mất.
- **Tác động:** iPhone hiển thị đã kết nối nhưng ESP thiếu HELLO/cấu hình hoặc dùng hệ số tọa độ mặc định. Lỗi phụ thuộc timing discovery.
- **Sửa tối thiểu:** chỉ chuyển sang trạng thái protocol-ready khi có đủ RX/TX và notification subscription đã thành công qua `didUpdateNotificationStateFor`. Bắt đầu handshake tại đó; chỉ dequeue sau khi native chấp nhận dữ liệu.

### P0-03 — Gắn kích thước fragment protocol với MTU khiến tile hợp lệ không gửi được

**Vị trí:** [mobile_app/src/transport.ts:110](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/transport.ts:110>), `mobile_app/src/transport.ts:161`.

- **Nguyên nhân:** `effectiveFragPayload()` giảm payload xuống `maxWriteLen - 4`, nhưng protocol vẫn chỉ cho 16 fragment. `sentTiles.add()` còn chạy trước khi `splitFrames()` có thể throw.
- **Tác động đã tái hiện:** tile 3.838 byte hợp lệ bị lỗi tại `maxWriteLen=182` vì cần 22 fragment; tại 20 byte cần 240 fragment. Sau exception, `hasTileSent()` vẫn trả `true`, nên tile có thể không được thử lại.
- **Sửa tối thiểu:** giữ fragmentation protocol ở giới hạn 240 byte, rồi chia **byte stream đã đóng frame** thành các BLE write vừa MTU. Hai đầu đã có stream parser. Chỉ đánh dấu tile sau enqueue thành công, và xác nhận residency sau ACK.

### P0-04 — Dẫn đường chỉ gửi 200 điểm và maneuver đầu tiên

**Vị trí:** [mobile_app/App.tsx:394](<F:/AI Coding/ev bike/moto_nav/mobile_app/App.tsx:394>), [core/map_state.cpp:167](<F:/AI Coding/ev bike/moto_nav/core/map_state.cpp:167>), `core/dead_reckoning.cpp:110`.

- **Nguyên nhân:** `handleStartRoute()` gửi duy nhất `geom.ptsU.slice(0, 200)` và `geom.maneuvers[0]`. `processFixAndStream()` không chuyển chunk hay maneuver. Core tiếp tục lấy tọa độ từ route; `sample_at_s()` trả thành công và clamp vào điểm cuối khi `s` vượt chunk.
- **Tác động:** sau điểm thứ 200, vị trí hiển thị có thể đứng ở cuối chunk dù xe tiếp tục chạy; chỉ dẫn rẽ đầu tiên giữ khoảng cách 0 thay vì chuyển sang lần rẽ kế tiếp. Reconnect/ESP reboot cũng không tải lại route đang hoạt động.
- **Sửa tối thiểu:** cập nhật cửa sổ route theo `s`, gửi `s0Dm` tương ứng trước khi hết chunk; gửi active/next maneuver khi thay đổi; tải lại chúng sau handshake/epoch mới. Core phải từ chối sample ngoài phạm vi chunk và dùng POSE làm fallback.

### P0-05 — `.mnav` có header hợp lệ nhưng index hỏng làm native trap

**Vị trí:** [MotoNavNativeModule.swift:19](<F:/AI Coding/ev bike/moto_nav/mobile_app/modules/motonav-native/ios/MotoNavNativeModule.swift:19>), `MotoNavNativeModule.swift:41`, `:74`.

- **Nguyên nhân:** constructor chỉ kiểm tra 24 byte, magic và version. `tileCount`/`indexOffset` chưa được đối chiếu kích thước file trước binary search; `readUInt32LE()` truy cập `Data[off]` trực tiếp.
- **Tác động:** file bị truncate hoặc index hỏng có thể đóng ứng dụng iPhone bằng bounds trap, thay vì trả lỗi map. `guard` kiểm tra payload ở dòng 48 xuất hiện quá muộn.
- **Sửa tối thiểu:** xác thực toàn bộ miền index ngay khi mở: `indexOffset >= headerSize`, `tileCount <= (fileSize-indexOffset)/16`; kiểm tra từng offset/length trước đọc, raw length hợp lệ và index được sắp thứ tự. Trả lỗi có kiểm soát.

### P0-06 — LCD draw thất bại có thể khóa render task vĩnh viễn

**Vị trí:** [firmware/src/main.cpp:345](<F:/AI Coding/ev bike/moto_nav/firmware/src/main.cpp:345>), `firmware/src/main.cpp:161`.

- **Nguyên nhân:** lấy semaphore bằng `portMAX_DELAY`, rồi bỏ qua kết quả `esp_lcd_panel_draw_bitmap()`. Nếu enqueue draw thất bại, không có completion callback trả semaphore. Lần tiếp theo chờ vô hạn. `xSemaphoreCreateBinary()` cũng chưa được kiểm tra trước `xSemaphoreGive()`.
- **Tác động:** màn hình và xử lý protocol trong `loop()` ngừng tiến triển; RX tiếp tục có thể đầy. Đây là đường lỗi xác định từ control flow, chưa tái hiện trên phần cứng.
- **Sửa tối thiểu:** kiểm tra allocation và mọi mã lỗi LCD; nếu submit thất bại phải trả lại semaphore hoặc chuyển driver sang trạng thái lỗi. Dùng timeout hữu hạn và phục hồi có giới hạn. Theo dõi buffer đang in-flight trước khi tái sử dụng.

## P1 (High — accuracy bugs, race conditions, battery/RAM spikes, edge-case failures)

### P1-01 — RX overflow cắt byte stream; simulator chủ động tạo điều kiện overflow

**Vị trí:** [core/map_state.hpp:25](<F:/AI Coding/ev bike/moto_nav/core/map_state.hpp:25>), [sim_pc/main_sim.cpp:711](<F:/AI Coding/ev bike/moto_nav/sim_pc/main_sim.cpp:711>), `firmware/src/main.cpp:155`.

- **Nguyên nhân:** ring nhận phần vừa chỗ và bỏ phần đuôi; caller không xử lý số byte được nhận. Simulator đọc hết socket rồi mới `process_rx()`. Burst chín tile lớn vượt ring 8 KiB. Parser không có cơ chế resync đáng tin cậy sau khi mất byte giữa frame.
- **Tác động:** mất tile/POSE, header bị đọc từ payload và session tiếp tục lỗi sau burst đầu.
- **Sửa tối thiểu:** simulator xử lý RX sau mỗi lần đọc hoặc giới hạn đọc theo dung lượng trống. Firmware cần backpressure/credit hoặc giới hạn message đang bay; khi overflow phải báo lỗi và reset session có phối hợp, không tiếp tục stream đã mất byte.

### P1-02 — Reset parser không reset state; reconnect giữ dữ liệu dở của kết nối cũ

**Vị trí:** [protocol/protocol_v2.hpp:321](<F:/AI Coding/ev bike/moto_nav/protocol/protocol_v2.hpp:321>), [sim_pc/main_sim.cpp:705](<F:/AI Coding/ev bike/moto_nav/sim_pc/main_sim.cpp:705>), `firmware/src/main.cpp:139`.

- **Nguyên nhân:** `FrameStreamParser::reset()` thiếu `state_ = State::READ_HDR`. Nếu reset giữa `READ_FRAG`, header mới bị ăn như payload cũ. Accept/disconnect hiện cũng không reset parser/RX session; phía điện thoại `resetTileCache()` không reset decoder/pending.
- **Tác động:** rút kết nối giữa frame rồi nối lại có thể làm phiên mới hỏng ngay từ HELLO; ACK/retry cũ còn ảnh hưởng phiên mới.
- **Sửa tối thiểu:** reset đầy đủ state parser; thêm lifecycle `beginSession/endSession` ở cả hai đầu để xóa partial RX/TX, decoder và pending. Thực hiện reset tại owner task sau khi producer cũ đã dừng.

### P1-03 — Retry tính từ lúc enqueue, không phải lúc gửi xong

**Vị trí:** [mobile_app/src/transport.ts:130](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/transport.ts:130>), `mobile_app/src/transport.ts:198`.

- **Nguyên nhân:** `sentAtMs` được đặt khi enqueue. Mỗi 500 ms tạo bản retry với sequence mới nhưng vẫn giữ các frame chưa gửi của bản cũ. Cache/epoch reset không hủy toàn bộ pending tương ứng.
- **Tác động đã tái hiện:** khi link không gửi được, sau ba retry có 12 frame nằm trong queue nhưng message đã bị báo thất bại. Khi kết nối hồi phục, dữ liệu lỗi thời vẫn được phát; route cũ có thể ghi đè route mới.
- **Sửa tối thiểu:** phân biệt `queued`, `sending`, `awaitingAck`; bắt đầu timeout sau fragment cuối được chấp nhận. Retry phải thay bản cũ, gắn generation và hủy mọi message cũ khi đổi route/session.

### P1-04 — NimBLE callback phá nguyên tắc một owner của engine

**Vị trí:** [firmware/src/main.cpp:133](<F:/AI Coding/ev bike/moto_nav/firmware/src/main.cpp:133>), [core/moto_nav_engine.cpp:32](<F:/AI Coding/ev bike/moto_nav/core/moto_nav_engine.cpp:32>), `firmware/src/main.cpp:308`.

- **Nguyên nhân:** `onConnect()` gọi `g_engine.queue_status()` từ NimBLE task; render task đồng thời tạo ACK/STATUS và pop TX. TX indices và sequence không atomic/không khóa. Các biến advertising được callback và `loop()` cùng sửa; `volatile` không tạo đồng bộ.
- **Tác động:** mất hoặc trộn byte ACK/STATUS, race trên advertising. C3 một core vẫn có task preemption; S3 còn có khả năng chạy đồng thời.
- **Sửa tối thiểu:** callback chỉ enqueue event kết nối và byte RX; xử lý status/advertising tại owner task. Dùng atomic hoặc queue cho cờ trao đổi giữa task.

### P1-05 — Firmware lấy TX ra trước khi biết có thể notify, không giới hạn theo MTU thực

**Vị trí:** [firmware/src/main.cpp:325](<F:/AI Coding/ev bike/moto_nav/firmware/src/main.cpp:325>), `firmware/src/main.cpp:223`.

- **Nguyên nhân:** `setMTU(247)` là cấu hình mong muốn; loop vẫn pop tối đa 240 byte rồi gọi `notify()` mà không kiểm tra subscription hay MTU peer. NimBLE 1.4.3 đang cài đặt trả về ngay nếu chưa có subscriber.
- **Tác động:** STATUS đầu phiên bị bỏ; tại ATT MTU 23, ngay một STATUS 21 byte đã vượt payload 20 byte. ACK/STATUS có thể bị mất hoặc không truyền đầy đủ.
- **Sửa tối thiểu:** chỉ drain TX sau subscription; chia stream theo `peerMTU-3`; giữ dữ liệu cho đến khi stack chấp nhận và xử lý lỗi gửi. Không xem `g_ble_connected` là đủ.

### P1-06 — Native BLE/TCP không có owner queue thống nhất; callback socket cũ làm hỏng phiên mới

**Vị trí:** [MotoNavNativeModule.swift:217](<F:/AI Coding/ev bike/moto_nav/mobile_app/modules/motonav-native/ios/MotoNavNativeModule.swift:217>), `MotoNavNativeModule.swift:236`, `:310`.

- **Nguyên nhân:** các synchronous Expo `Function` đọc/ghi peripheral, characteristic và `tcpConn` trên calling thread, trong khi callback chạy `.main`. TCP callbacks không kiểm tra connection identity; EOF không xóa connection hiện tại; send completion bỏ qua error.
- **Tác động:** reconnect nhanh có thể nhận `disconnected` từ socket cũ sau khi socket mới ready; write báo thành công dù connection chưa ready/đã hỏng. BLE check-and-write có race với disconnect.
- **Sửa tối thiểu:** đưa toàn bộ state và thao tác I/O về một serial queue; dùng `AsyncFunction`/native send queue thay các synchronous check-then-write. Gắn generation vào callback, kiểm tra connection identity và truyền send error về session. Hành vi calling thread này được mô tả trong [Expo Module API](https://docs.expo.dev/modules/module-api/).

### P1-07 — BLE và TCP dùng chung trạng thái/decoder nhưng không có chuyển phiên

**Vị trí:** [mobile_app/App.tsx:292](<F:/AI Coding/ev bike/moto_nav/mobile_app/App.tsx:292>), `mobile_app/App.tsx:105`, `:456`.

- **Nguyên nhân:** cả hai nhóm event cùng sửa `connected` và feed một `MotoNavSession`. Chọn BLE/TCP chỉ đổi `linkKind`; không đóng transport cũ hoặc reset session. Queue được gửi theo loại transport hiện tại.
- **Tác động:** đang nối TCP, chọn BLE có thể vẫn thấy `connected=true`, gửi vào BLE chưa sẵn sàng hoặc nhấn nút lại disconnect nhầm transport. Byte/ACK từ phiên cũ có thể lọt vào decoder mới.
- **Sửa tối thiểu:** một `activeTransport + generation`; khi đổi loại phải kết thúc phiên cũ, reset decoder/queue, rồi kết nối mới. Bỏ mọi event không khớp transport và generation đang hoạt động.

### P1-08 — BLE restoration và cleanup peripheral chưa hoàn chỉnh

**Vị trí:** [MotoNavNativeModule.swift:192](<F:/AI Coding/ev bike/moto_nav/mobile_app/modules/motonav-native/ios/MotoNavNativeModule.swift:192>), `MotoNavNativeModule.swift:208`, `:323`, `:360`.

- **Nguyên nhân:** central chỉ được tạo khi người dùng gọi `connectBle`; không tái tạo sớm khi app được relaunch để restore. Restore chỉ gán peripheral, chưa phục hồi discovery/subscription. `startOrResumeBle()` ưu tiên peripheral cũ trước UUID mới; disconnect không `stopScan()`, còn discovery callback vẫn connect.
- **Tác động:** sau system termination, bật/tắt Bluetooth hoặc đổi thiết bị, app có thể không phục hồi dữ liệu, nối lại thiết bị cũ, hoặc tiếp tục kết nối sau khi người dùng đã hủy.
- **Sửa tối thiểu:** tạo central với restore identifier trong lifecycle khởi động native; xử lý riêng peripheral restored-connected/restored-connecting; rediscover khi cần. Khi hủy/đổi target: dừng scan, clear characteristic và kiểm tra generation/autoReconnect trong mọi callback. Đối chiếu [Core Bluetooth background restoration](https://developer.apple.com/library/archive/documentation/NetworkingInternetWeb/Conceptual/CoreBluetooth_concepts/CoreBluetoothBackgroundProcessingForIOSApps/PerformingTasksWhileYourAppIsInTheBackground.html).

### P1-09 — Cache điện thoại là “đã từng gửi”, không phản ánh chín tile còn trên ESP

**Vị trí:** [mobile_app/src/transport.ts:136](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/transport.ts:136>), [mobile_app/App.tsx:208](<F:/AI Coding/ev bike/moto_nav/mobile_app/App.tsx:208>), [core/map_state.cpp:110](<F:/AI Coding/ev bike/moto_nav/core/map_state.cpp:110>).

- **Nguyên nhân:** `sentTiles` không loại tile theo eviction của ESP. App gửi 3×3 quanh xe rồi thêm corridor 600 m phía trước/150 m phía sau, có thể vượt chín slot. ESP cập nhật “LRU” khi ghi, không khi dùng.
- **Tác động:** tile corridor đẩy tile gần xe ra ngoài; quay lại đường cũ không gửi lại vì điện thoại vẫn nhớ “đã gửi”. Lỗi tương tự tồn tại trong `tools/phone_sim.py:701`.
- **Sửa tối thiểu:** duy trì tập working-set tối đa theo capacity, ưu tiên tile đang nhìn thấy; mô phỏng chính xác eviction sau ACK hoặc thêm phản hồi residency. Bounded cache phải thay `sentTiles` vô hạn.

### P1-10 — Maneuver bị gắn vào cuối step thay vì đầu step

**Vị trí:** [mobile_app/src/route_adapter.ts:224](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/route_adapter.ts:224>).

- **Nguyên nhân:** cộng `st.distanceM` trước khi gán `sTurnM`. Navigation instruction mô tả hành động để đi vào/current step; khoảng cách của chính step nằm sau hành động đó. Xem [Google RouteLegStep](https://developers.google.com/maps/documentation/routes/reference/rest/v2/TopLevel/computeRoutes#RouteLegStep).
- **Tác động:** lệnh rẽ có thể xuất hiện trễ cả chiều dài đoạn đường. Ví dụ step “rẽ trái, đi 300 m” được đặt tại cuối 300 m.
- **Sửa tối thiểu:** lưu maneuver tại `sCursor` trước khi cộng distance; tốt hơn giữ `startLocation`/step polyline và chiếu lên geometry dùng để snap, tránh lệch giữa khoảng cách provider và polyline lượng tử hóa.

### P1-11 — Reroute chưa được nối vào App và state machine không retry sau thất bại

**Vị trí:** [mobile_app/App.tsx:189](<F:/AI Coding/ev bike/moto_nav/mobile_app/App.tsx:189>), [mobile_app/src/nav_engine.ts:364](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/nav_engine.ts:364>), `mobile_app/src/nav_engine.ts:246`.

- **Nguyên nhân:** App không xử lý `est.rerouteTriggered`. Trong state machine, trigger nằm dưới điều kiện `!offRoute`; lần đầu đặt `offRoute=true`, còn `markRerouteFailed()` chỉ xóa `rerouteInFlight`.
- **Tác động:** HUD có thể báo “TÍNH LẠI” nhưng không có request. Kể cả nối request vào App, một lần thất bại sẽ ngăn các lần retry sau. Đã tái hiện một trigger đầu và không có trigger tiếp sau cooldown.
- **Sửa tối thiểu:** App thực hiện request reroute có generation; khi thất bại gọi `markRerouteFailed()`. Tách retry/cooldown khỏi điều kiện phát hiện chuyển sang off-route.

### P1-12 — Khởi hành chậm có thể giữ `STOPPED` vô thời hạn

**Vị trí:** [mobile_app/src/nav_engine.ts:211](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/nav_engine.ts:211>), `mobile_app/src/nav_engine.ts:302`, `:310`.

- **Nguyên nhân:** trạng thái ban đầu là `STOPPED` nhưng `stopAnchorU=null`. Anchor chỉ được đặt khi chuyển từ trạng thái khác về STOPPED, nên nhánh thoát theo quãng đường di chuyển không hoạt động lúc khởi động.
- **Tác động đã tái hiện:** đi ở 1,8 m/s, khoảng 6,48 km/h, qua nhiều fix và hàng chục mét vẫn trả `STOPPED`, tốc độ 0. Rất sát tình huống dắt xe/ra khỏi hẻm.
- **Sửa tối thiểu:** đặt stop anchor từ GPS fix hợp lệ đầu tiên khi đang STOPPED; reset timer/anchor nhất quán khi bắt đầu session hoặc sau khoảng mất GPS dài.

### P1-13 — POSE ở chế độ `SLOW` tự mâu thuẫn giữa tọa độ và tiến độ

**Vị trí:** [mobile_app/src/nav_engine.ts:405](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/nav_engine.ts:405>), `mobile_app/src/nav_engine.ts:435`, `core/dead_reckoning.cpp:118`.

- **Nguyên nhân:** tọa độ lấy tại `sPrevM + 6`, nhưng `sM` vẫn là `sPrevM`. ESP lại tái dựng vị trí từ `sM`.
- **Tác động:** điện thoại tính tile/làn/biển tại vị trí đi trước 6 m, còn ESP hiển thị vị trí khác; ở hẻm ngắn có thể lấy nhầm phía sau góc rẽ.
- **Sửa tối thiểu:** lấy tọa độ tại `sPrevM`; chỉ dùng lookahead để tính hướng, như nhánh MOVING.

### P1-14 — GPS cũ được làm mới giả; timeout DR gây nhảy lùi và giữ tốc độ cũ

**Vị trí:** [mobile_app/App.tsx:205](<F:/AI Coding/ev bike/moto_nav/mobile_app/App.tsx:205>), `mobile_app/App.tsx:287`, [core/dead_reckoning.cpp:92](<F:/AI Coding/ev bike/moto_nav/core/dead_reckoning.cpp:92>).

- **Nguyên nhân:** reconnect gửi lại `lastFixRef` nhưng đóng timestamp bằng `Date.now()`, không kiểm tra tuổi fix. Core lấy thời điểm nhận làm freshness. Sau năm giây, DR đổi từ ngoại suy một giây về `dr_dt_ms=0`; `fused_speed()` vẫn dùng tốc độ POSE cũ.
- **Tác động:** vị trí lưu từ trước có thể được xem là GPS mới; mất sóng làm xe nhảy lùi khoảng quãng đường đi trong một giây và tiếp tục hiển thị tốc độ cũ.
- **Sửa tối thiểu:** loại fix quá tuổi/out-of-order trước khi stream; giữ tuổi nguồn qua protocol nếu cần. Khi hết hạn, giữ vị trí hiển thị cuối và đánh dấu tốc độ không còn hợp lệ, thay vì tính lại từ điểm gốc.

### P1-15 — Big Arrow không hiển thị cảnh báo stale/GPS lost/off-route

**Vị trí:** [core/hud_240x320.cpp:395](<F:/AI Coding/ev bike/moto_nav/core/hud_240x320.cpp:395>), `core/hud_240x320.cpp:428`, `:468`.

- **Nguyên nhân:** nhánh Big Arrow/Arrived `return` trước phần vẽ warning strip.
- **Tác động:** chế độ người lái dễ dùng nhất vẫn hiển thị mũi tên và khoảng cách cũ khi GPS/link đã mất, trong khi Map mode mới có cảnh báo.
- **Sửa tối thiểu:** vẽ trạng thái validity chung cho mọi screen mode trước khi return; khi stale/off-route, giảm độ tin cậy hoặc thay chỉ dẫn bằng trạng thái tương ứng.

### P1-16 — Làn và biển báo không có TTL; clear một lần là không đủ

**Vị trí:** [core/moto_nav_engine.cpp:173](<F:/AI Coding/ev bike/moto_nav/core/moto_nav_engine.cpp:173>), `core/moto_nav_engine.cpp:184`, [mobile_app/App.tsx:238](<F:/AI Coding/ev bike/moto_nav/mobile_app/App.tsx:238>).

- **Nguyên nhân:** core lưu `has_lane_info`/`has_traffic_sign` mà không có thời điểm hết hạn. App chỉ gửi clear làn một lần khi `hadLanesRef` chuyển false; lane/sign matching vẫn chạy khi estimate không còn GPS tốt.
- **Tác động:** mất gói clear hoặc mất BLE giữ làn/giới hạn tốc độ của đường trước vô thời hạn. Alert free-ride dùng `dist_m` cũng không tự giảm khi hết cập nhật.
- **Sửa tối thiểu:** thêm `*_rx_ms` và TTL; ẩn hoặc đánh dấu unknown khi GPS/session không hợp lệ. Gửi clear idempotent định kỳ hoặc qua đường reliable.

### P1-17 — Permission GPS thiếu xử lý kết quả; disconnect vẫn bật GPS nền

**Vị trí:** [MotoNavNativeModule.swift:86](<F:/AI Coding/ev bike/moto_nav/mobile_app/modules/motonav-native/ios/MotoNavNativeModule.swift:86>), `MotoNavNativeModule.swift:163`, [mobile_app/App.tsx:354](<F:/AI Coding/ev bike/moto_nav/mobile_app/App.tsx:354>).

- **Nguyên nhân:** thiếu `locationManagerDidChangeAuthorization` và `didFailWithError`; App không nhận trạng thái denied/restricted. `toggleConnection()` gọi `startLocation()` cả khi disconnect; không có đường gọi `stopLocation()` từ App.
- **Tác động:** người dùng từ chối quyền chỉ thấy chờ GPS; sau chuyến đi, `BestForNavigation`, không distance filter, không auto-pause và background session có thể tiếp tục tiêu pin.
- **Sửa tối thiểu:** phát authorization/error event, hiển thị trạng thái và lối mở Settings; quản lý GPS theo navigation session, dừng/invalidate khi kết thúc.

Gọi trực tiếp `requestAlwaysAuthorization()` **không tự nó là lỗi trên iOS 13+**; Apple hỗ trợ luồng provisional authorization. `CLBackgroundActivitySession` hiện được giữ bằng property và invalidate trong `stopLocation()` là đúng hướng. Vấn đề là thiếu lifecycle và xử lý kết quả, không phải bắt buộc thay bằng chuỗi hai lời gọi trong mọi trường hợp. [Apple authorization](https://developer.apple.com/documentation/corelocation/cllocationmanager/requestalwaysauthorization()), [background activity session](https://developer.apple.com/documentation/corelocation/clbackgroundactivitysession-3mzv3).

### P1-18 — Cảnh báo làn “100 m phía trước” thực tế bị cắt còn khoảng 25 m

**Vị trí:** [mobile_app/src/signs_lanes.ts:200](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/signs_lanes.ts:200>), [tools/phone_sim.py:234](<F:/AI Coding/ev bike/moto_nav/tools/phone_sim.py:234>).

- **Nguyên nhân:** tính `perpM` tới segment đã clamp rồi loại nếu vượt `radiusM`, trước khi kiểm tra `warnAheadM`. Với điểm nằm trước đầu segment, đó là khoảng cách tới đầu segment, không phải khoảng cách ngang.
- **Tác động đã tái hiện:** nằm đúng hướng làn, cách đầu đoạn 80 m, `warnAheadM=100`, `radiusM=25` vẫn không có cảnh báo; 20 m mới xuất hiện.
- **Sửa tối thiểu:** dùng khoảng cách vuông góc tới đường kéo dài khi `tRaw<0`, rồi kiểm tra riêng khoảng cách dọc `aheadM`; giữ logic segment cho `0≤tRaw≤1`.

### P1-19 — Giới hạn tốc độ chọn đoạn đầu tiên trong bán kính, không chọn đường đang đi

**Vị trí:** [mobile_app/src/signs_lanes.ts:257](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/signs_lanes.ts:257>).

- **Nguyên nhân:** gặp speed zone đầu tiên cách không quá 25 m thì `break`; không so khoảng cách tốt nhất, hướng xe hoặc route association.
- **Tác động:** đường song song, đường gom hoặc giao cắt có thể nhận giới hạn của đường khác; thứ tự dữ liệu quyết định kết quả và cảnh báo overspeed.
- **Sửa tối thiểu:** chấm điểm các ứng viên theo khoảng cách, hướng và route hiện tại; giữ hysteresis. Nếu ứng viên không phân biệt được thì trả unknown, không lấy tùy ý bản ghi đầu.

### P1-20 — Đường nền dùng hết vertex budget trước khi route được chiếu

**Vị trí:** [core/band_renderer.cpp:338](<F:/AI Coding/ev bike/moto_nav/core/band_renderer.cpp:338>), `core/band_renderer.cpp:421`.

- **Nguyên nhân:** toàn bộ road được thêm trước; route chỉ dùng phần còn lại của 3.072 vertex/512 poly. Khi thiếu chỗ, route bị bỏ hoặc lấy mẫu theo stride. Culling road chỉ xét Y nên road ngoài màn hình theo X vẫn tiêu budget.
- **Tác động:** tại tile dày đặc, tuyến quan trọng nhất biến mất hoặc nối tắt qua góc rẽ. Đây là lỗi chất lượng hiển thị dù bounds checks vẫn hoạt động.
- **Sửa tối thiểu:** dành trước budget cho route nhìn thấy và một `DrawPoly`; cull cả X/Y với margin stroke. Giữ route vẽ cuối nhưng không cấp phát cuối.

### P1-21 — Giới hạn số học chưa được áp dụng ở biên protocol

**Vị trí:** [protocol/protocol_v2.cpp:17](<F:/AI Coding/ev bike/moto_nav/protocol/protocol_v2.cpp:17>), `protocol/protocol_v2.cpp:322`, [core/dead_reckoning.cpp:131](<F:/AI Coding/ev bike/moto_nav/core/dead_reckoning.cpp:131>), [core/fixed_math.hpp:29](<F:/AI Coding/ev bike/moto_nav/core/fixed_math.hpp:29>).

- **Nguyên nhân:** HELLO chấp nhận `cos_lat0_q15=0`, dẫn tới chia 0 ở DR. POSE chấp nhận toàn miền `int32_t` rồi nhân 16; route cộng delta không kiểm tra overflow. `abs_i32(INT_MIN)` và `floor_div_512(INT_MIN)` cũng không an toàn. `isqrt32/64(UINT*_MAX)` làm `(x+1)` wrap về 0 rồi chia cho 0.
- **Tác động:** dữ liệu malformed nhưng đúng framing có thể gây undefined behavior, tọa độ hỏng hoặc crash. Đây không phải khẳng định tọa độ Việt Nam bình thường làm tràn; đầu vào cực trị mới kích hoạt các nhánh này.
- **Sửa tối thiểu:** xác thực version, cosine và miền tọa độ tại decoder; cộng/nhân bằng kiểu rộng rồi kiểm tra trước narrowing. Khởi tạo sqrt bằng `(n >> 1) + (n & 1)`; xử lý `INT_MIN` rõ ràng. Trong projection, clamp kết quả `int64_t` trước cast, không sau cast như `band_renderer.cpp:292`.

### P1-22 — PBF giải mã sai `Node.id` và offset âm

**Vị trí:** [tools/build_tiles.py:201](<F:/AI Coding/ev bike/moto_nav/tools/build_tiles.py:201>), `tools/build_tiles.py:252`.

- **Nguyên nhân:** `Node.id` dạng non-dense là `sint64` nhưng được dùng nguyên varint; `lat_offset/lon_offset` là signed `int64` nhưng không sign-extend. Schema chính thức xác nhận các kiểu này. [OSM PBF schema](https://raw.githubusercontent.com/openstreetmap/OSM-binary/master/osmpbf/osmformat.proto).
- **Tác động đã tái hiện:** node ID 1 được lưu dưới key 2; offset âm tạo vĩ độ khoảng `18.446.744.073°`. Way references không tìm được node hoặc projection hoàn toàn sai.
- **Sửa tối thiểu:** ZigZag-decode `Node.id`; chuyển varint offset sang signed 64-bit theo two’s complement. Kiểm tra latitude/longitude hợp lệ trước projection.

### P1-23 — Lọc node theo bbox làm mất đường hoặc tạo đường giả qua node thiếu

**Vị trí:** [tools/build_tiles.py:231](<F:/AI Coding/ev bike/moto_nav/tools/build_tiles.py:231>), `tools/build_tiles.py:288`, `tools/build_tiles.py:756`.

- **Nguyên nhân:** chỉ giữ node trong bbox có padding; quyết định giữ way dựa trên node đã gặp. Khi dựng geometry, node thiếu bị bỏ qua nhưng hai node còn lại vẫn được nối.
- **Tác động:** segment đi xuyên bbox nhưng hai đầu ở ngoài bị bỏ; way đi ra ngoài rồi trở vào có thể thành đường chéo giả. Đã tái hiện refs `[1,2,3]`, thiếu node 2, vẫn xuất polyline liên tục `[1,3]`.
- **Sửa tối thiểu:** thu thập references trước và đọc đủ node cần thiết bằng hai pass, sau đó clip segment. Tối thiểu phải tách chain tại reference thiếu, không nối qua khoảng thiếu.

### P1-24 — Tile có 256 polyline làm builder chết trước bước pruning

**Vị trí:** [tools/build_tiles.py:465](<F:/AI Coding/ev bike/moto_nav/tools/build_tiles.py:465>), [tools/protocol_v2.py:233](<F:/AI Coding/ev bike/moto_nav/tools/protocol_v2.py:233>).

- **Nguyên nhân:** encode `n_poly` vào `u8` trước khi kiểm tra byte budget và loại đường.
- **Tác động đã tái hiện:** 256 đoạn ngắn trong một tile gây `struct.error: 'B' format requires 0 <= number <= 255`; toàn bộ quá trình build dừng dù có thể giảm số polyline để hợp lệ.
- **Sửa tối thiểu:** áp dụng cả giới hạn số lượng `≤255` và giới hạn byte **trước encode**; tính kích thước dự kiến hoặc prune theo vòng có điều kiện count. Xuất thống kê các đường bị loại để kiểm tra chất lượng.

### P1-25 — Profile S3 AMOLED chưa tương ứng với driver và flash thực được cấu hình

**Vị trí:** [firmware/platformio.ini:36](<F:/AI Coding/ev bike/moto_nav/firmware/platformio.ini:36>), [firmware/include/board_config.h:35](<F:/AI Coding/ev bike/moto_nav/firmware/include/board_config.h:35>), `firmware/src/main.cpp:208`.

- **Nguyên nhân:** profile khai báo AMOLED 466×466/N16R8 nhưng vẫn khởi tạo `esp_lcd_new_panel_st7789()` với SPI thông thường. Board definition `esp32-s3-devkitc-1` đang cài là N8/8 MB, trong khi partition table kết thúc tại 16 MB và không override flash size.
- **Tác động:** chưa thể coi environment này là firmware hoạt động cho AMOLED; build/flash layout và panel initialization không khớp phần cứng được quảng bá.
- **Sửa tối thiểu:** chốt board/panel cụ thể; khai báo flash 16 MB và PSRAM đúng; chọn driver/init sequence/bus tương ứng qua nhánh board. Chỉ bật capability đã thực sự triển khai.

### P1-26 — USB mirror không có bước bật stream từ simulator

**Vị trí:** [sim_pc/main_sim.cpp:289](<F:/AI Coding/ev bike/moto_nav/sim_pc/main_sim.cpp:289>), [firmware/src/main.cpp:318](<F:/AI Coding/ev bike/moto_nav/firmware/src/main.cpp:318>), `firmware/src/main.cpp:357`.

- **Nguyên nhân:** firmware mặc định tắt mirror và đợi ký tự `M`; simulator mở COM với `GENERIC_READ`, exclusive, và không gửi lệnh. `Serial.write()` cũng không kiểm tra short write; frame không có sequence/CRC.
- **Tác động:** mở preview sau boot có thể không có hình, và không thể mở terminal khác để bật stream khi COM đã bị giữ. Byte mất có thể làm hỏng band hoặc resync nhầm magic trong pixel.
- **Sửa tối thiểu:** mở read/write, gửi lệnh bật/tắt idempotent và có ACK; xử lý partial write, thêm sequence/checksum. Receiver cần lấy kích thước từ profile nếu hỗ trợ cả S3.

### P1-27 — Benchmark khởi động để lại POSE giả trong engine thật

**Vị trí:** [firmware/src/main.cpp:249](<F:/AI Coding/ev bike/moto_nav/firmware/src/main.cpp:249>), `firmware/src/main.cpp:300`.

- **Nguyên nhân:** benchmark ghi HELLO/POSE giả trực tiếp vào `g_engine.mutable_state()` và không phục hồi sau đo.
- **Tác động:** khi chưa có iPhone, thiết bị có thể hiển thị vị trí/tốc độ demo như dữ liệu sử dụng thật, rồi chuyển sang trạng thái stale. Benchmark còn làm baseline session đầu tiên không sạch.
- **Sửa tối thiểu:** chỉ chạy benchmark dưới build flag, dùng engine riêng, hoặc reset hoàn chỉnh trước khi bắt đầu BLE. Không reset engine đang có callback producer hoạt động.

## P2 (Medium/Low — maintainability, YAGNI cleanup, minor polish)

### P2-01 — `VIEW_CFG.rotation` và brightness được nhận nhưng không áp dụng

**Vị trí:** [core/moto_nav_engine.cpp:163](<F:/AI Coding/ev bike/moto_nav/core/moto_nav_engine.cpp:163>), `core/band_renderer.cpp:281`, `firmware/src/main.cpp:293`.

- **Nguyên nhân:** chỉ gán `state_.view_cfg`; renderer đọc `state_.north_up`, còn PWM được đặt cố định lúc setup.
- **Tác động:** nút North-Up/brightness trên iPhone thay đổi UI nhưng không đổi màn hình xe.
- **Sửa tối thiểu:** ánh xạ rotation sang state renderer; chuyển brightness hợp lệ sang owner firmware để cập nhật PWM.

### P2-02 — HUD có bố cục chồng lấn ở 240×320 và khi số làn lớn

**Vị trí:** [core/hud_240x320.cpp:129](<F:/AI Coding/ev bike/moto_nav/core/hud_240x320.cpp:129>), `core/hud_240x320.cpp:184`, `:419`.

- **Nguyên nhân:** ba cụm bottom bar không có vùng clip độc lập; lane cell bị ép tối thiểu 22 px dù tổng chiều rộng không đủ. Big Arrow đặt tên đường quanh y=224 và biển tốc độ quanh cùng vùng.
- **Tác động:** nội dung dài/8 làn bị đè hoặc cắt; không thấy bằng chứng ghi vượt framebuffer vì primitive có clipping.
- **Sửa tối thiểu:** chia các vùng layout cố định, truncate theo chiều rộng; giảm lane cell theo chỗ thực có hoặc dùng dạng compact; tách vùng tên đường khỏi biển.

### P2-03 — `RouteRing` làm tròn sai nội suy âm

**Vị trí:** [core/map_state.cpp:192](<F:/AI Coding/ev bike/moto_nav/core/map_state.cpp:192>).

- **Nguyên nhân:** trừ 2048 rồi arithmetic right shift cho số âm làm lệch thêm một đơn vị ngay cả khi kết quả chia là số nguyên.
- **Tác động:** tuyến đi theo chiều tọa độ giảm bị lệch có hệ thống khoảng một map unit ở nội suy, tạo bất đối xứng và jitter nhỏ.
- **Sửa tối thiểu:** làm tròn đối xứng bằng `-(((-v)+2048)>>12)` cho nhánh âm trong miền an toàn, hoặc helper chia/làm tròn có định nghĩa rõ.

### P2-04 — CI chưa tái lập được đầy đủ từ checkout

**Vị trí:** [.github/workflows/build-ios-dev-client.yml:43](<F:/AI Coding/ev bike/moto_nav/.github/workflows/build-ios-dev-client.yml:43>), `build-ios-dev-client.yml:64`, `:95`, [mobile_app/package.json:11](<F:/AI Coding/ev bike/moto_nav/mobile_app/package.json:11>).

- **Nguyên nhân:** không có JS lockfile trong snapshot; workflow dùng `npm install`, clean prebuild và `pod install --repo-update`, toolchain Xcode không được chọn cố định. Hai asset Hanoi hiện tồn tại trên disk nhưng chưa được Git track; workflow đọc chúng ngay từ bước Swift.
- **Tác động:** dependency có thể thay đổi giữa hai build; checkout chỉ gồm file tracked hiện tại thiếu asset bắt buộc. IPA unsigned được đặt tên rõ ràng nên không coi việc chưa ký là lỗi.
- **Sửa tối thiểu:** đưa asset vào nguồn phân phối tái lập được hoặc download theo checksum; thêm lockfile và `npm ci`; pin Xcode/CocoaPods, kiểm soát Pod resolution. Không dựa vào file chỉ có trên máy phát triển.

### P2-05 — Record/replay không bảo toàn session và thời gian pause

**Vị trí:** [sim_pc/main_sim.cpp:436](<F:/AI Coding/ev bike/moto_nav/sim_pc/main_sim.cpp:436>), `sim_pc/main_sim.cpp:693`, `:714`.

- **Nguyên nhân:** payload trace đọc thiếu vẫn được push; version chưa được xác thực đầy đủ; trace không ghi connect/disconnect/reset. Pause ngừng replay nhưng wall-clock tiếp tục, unpause bơm toàn bộ backlog vào ring.
- **Tác động:** replay khác phiên ghi thật, có dữ liệu zero-padding hoặc overflow; khó phân biệt regression core với lỗi harness.
- **Sửa tối thiểu:** kiểm tra số byte đọc, version và timestamp; ghi lifecycle event; dùng replay clock trừ thời gian pause và drain engine theo từng chunk.

### P2-06 — TCP simulator bỏ qua partial send; `phone_sim` giữ timeout gửi quá ngắn

**Vị trí:** [sim_pc/main_sim.cpp:265](<F:/AI Coding/ev bike/moto_nav/sim_pc/main_sim.cpp:265>), [tools/phone_sim.py:634](<F:/AI Coding/ev bike/moto_nav/tools/phone_sim.py:634>).

- **Nguyên nhân:** nonblocking `send()` được gọi một lần và bỏ qua return. `phone_sim` đặt timeout 20 ms để drain RX nhưng không phục hồi trước `sendall()` kế tiếp; EOF chỉ thoát vòng đọc, không báo disconnect.
- **Tác động:** khi máy chậm/backpressure, ACK stream mất phần đuôi hoặc script timeout và dừng không đúng nguyên nhân; kết quả kiểm thử thiếu tin cậy.
- **Sửa tối thiểu:** giữ TX buffer và offset cho tới khi gửi hết; retry `WSAEWOULDBLOCK` theo readiness. Tách timeout gửi/đọc và coi EOF là kết thúc session.

### P2-07 — Benchmark routing có thể ghi “LIVE” cho dữ liệu tổng hợp

**Vị trí:** [tools/bench_routing.py:386](<F:/AI Coding/ev bike/moto_nav/tools/bench_routing.py:386>), `tools/bench_routing.py:396`, `:257`.

- **Nguyên nhân:** chỉ cần một API key thì `use_sample=false`; provider thiếu key được thay bằng `synthesize_sample_pair()`, nhưng report toàn cục vẫn ghi `LIVE API BENCHMARK`.
- **Tác động:** quyết định chọn provider dựa trên so sánh một route thật với một route giả mà nhãn không thể hiện.
- **Sửa tối thiểu:** lưu provenance theo từng provider/result; ghi `LIVE/SYNTHETIC/MISSING` riêng. Không đưa synthetic vào kết luận so sánh live.

### P2-08 — Stack C3 và benchmark chưa chứng minh được tải xấu nhất

**Vị trí:** [core/map_state.cpp:124](<F:/AI Coding/ev bike/moto_nav/core/map_state.cpp:124>), [firmware/src/main.cpp:249](<F:/AI Coding/ev bike/moto_nav/firmware/src/main.cpp:249>), `firmware/src/main.cpp:364`.

- **Nguyên nhân:** `PointI32 tmp[768]` dùng 6.144 byte stack ngay trong xử lý route. Benchmark seed POSE/HUD nhưng không tạo cảnh tile/route dày; loop còn cộng delay 30 ms sau thời gian render/DMA.
- **Tác động:** margin stack của loop task C3 nhỏ, nhưng chưa đủ bằng chứng để khẳng định đã overflow. Số benchmark hiện tại không chứng minh 30 FPS khi nhận route/tile và vẽ cảnh nặng.
- **Sửa tối thiểu:** chuyển scratch sang storage thuộc engine hoặc decode hai pass; đo stack high-water/minimum heap và frame time trong cảnh dense kèm BLE burst. Dùng deadline frame thay delay cố định cộng dồn.

### P2-09 — Traffic matcher quét toàn bộ dataset mỗi fix

**Vị trí:** [mobile_app/src/signs_lanes.ts:257](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/signs_lanes.ts:257>), `mobile_app/src/signs_lanes.ts:280`, [mobile_app/src/nav_engine.ts:139](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/nav_engine.ts:139>).

- **Nguyên nhân:** quét mọi zone; với mỗi alert phù hợp hướng lại gọi `findSnapCandidates()` quét route từ đầu. Asset Hanoi hiện có **53.220 zone và 1.609 alert**, đã đọc trực tiếp header/module.
- **Tác động:** CPU và thời gian JS tăng theo `zones + alerts × route vertices`, ảnh hưởng pin và nhịp gửi POSE trên tuyến dài. Chưa đo mức tiêu pin thực trên iPhone.
- **Sửa tối thiểu:** bucket zone/alert theo tile; binary search khoảng `s` trên route và chỉ xét corridor gần xe. Cache association alert→route theo route ID.

### P2-10 — Pin người dùng chỉ tồn tại trong RAM

**Vị trí:** [mobile_app/App.tsx:53](<F:/AI Coding/ev bike/moto_nav/mobile_app/App.tsx:53>), `mobile_app/App.tsx:432`, [mobile_app/src/signs_lanes.ts](<F:/AI Coding/ev bike/moto_nav/mobile_app/src/signs_lanes.ts>).

- **Nguyên nhân:** `UserPinStore` được giữ bằng `useRef`; thao tác pin chỉ thêm vào store và cập nhật số lượng, chưa persist hoặc đưa vào tracker đang chạy.
- **Tác động:** người dùng ghi nhận biển thực địa nhưng mất khi app bị đóng/jetsam; pin vừa thêm cũng chưa tác động cảnh báo.
- **Sửa tối thiểu:** lưu bền ngay sau thêm/sửa, load khi mở app và cung cấp export; nếu pin được dùng trực tiếp, cập nhật tracker bằng ID ổn định để tránh trùng.

## Cải tiến ưu tiên theo ROI

1. **Sửa transport trước:** message không bị xen fragment, tách protocol framing khỏi MTU, chỉ gửi khi BLE thật sự ready, dequeue theo kết quả gửi. Bao phủ P0-01 đến P0-03 bằng test backpressure.
2. **Hoàn thiện vòng đời tuyến:** rolling chunk, chuyển maneuver, đúng `sTurnM`, reroute và tải lại sau reconnect/epoch. Đây là điều kiện để dẫn đường qua nhiều ngã rẽ.
3. **Thống nhất session/owner:** một owner engine firmware, một queue native, generation cho BLE/TCP; reset đầy đủ parser và pending.
4. **Sửa cache theo capacity và ACK:** giới hạn working-set chín tile, giữ tile nhìn thấy, gửi lại sau eviction.
5. **Đưa freshness thành quy tắc xuyên suốt:** tuổi GPS nguồn, freeze DR đúng, cảnh báo trong mọi screen mode, TTL cho làn/biển.
6. **Bịt các đường crash/hang:** bounds `.mnav`, validation số học, xử lý lỗi DMA và semaphore.
7. **Sửa pipeline dữ liệu:** signed PBF, references/bbox, giới hạn polyline trước encode; giữ các ca đã tái hiện làm regression test.
8. **Chốt kiểm chứng thiết bị:** C3 dense-map + BLE burst + stack high-water; iPhone lock-screen/reconnect/permission-denied; S3 chỉ kiểm thử sau khi profile khớp panel và flash.
9. **Khóa đầu vào CI và sửa harness:** asset/lockfile/toolchain, partial send, replay lifecycle và provenance benchmark.