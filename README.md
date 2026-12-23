# MotoNav v2.1 — Hệ thống dẫn đường xe máy Việt Nam (PC-first + ESP32-C3/S3)

## Chạy thử 1 lệnh trên Windows
```bat
moto_nav\run_demo.bat
```
Mở đồng thời cửa sổ `sim_pc.exe` (240×320 phóng 2× @ 60 FPS) và `phone_sim.py` chạy đủ kịch bản giao thông VN (dừng đèn đỏ, cua hẻm 8 km/h, đổi theme Đêm/Nắng gắt, vòng xoay, rẽ nhầm hẻm song song 10 m, mất GPS 5s).

Các nút bấm cứng ngay dưới màn hình `sim_pc.exe` (và phím tắt tương ứng):
- `ZOOM +` / `ZOOM -` (`+`/`-` hoặc cuộn chuột): Phóng to / Thu nhỏ 6 nấc (`60m`, `85m`, `115m`, `155m`, `210m`, `300m`)
- `AUTO Z` (`0` / `Z`): Bật lại Auto-Zoom theo tốc độ & khoảng cách tới ngã rẽ
- `BẮC / XE` (`N`): Khóa hướng Bắc lên trên (North-Up) hoặc xoay theo đầu xe
- `< TRÁI` / `^ LÊN` / `v XUỐNG` / `PHẢI >` (phím mũi tên hoặc kéo chuột trên map): Dịch chuyển xem xung quanh
- `TÂM XE` (`C`): Đưa bản đồ về lại vị trí xe
- `L`: Đổi nhanh các mẫu thanh phân làn xe máy (4 làn cấm 2 trong / 3 làn BRT / 5 làn / Tắt); dữ liệu tuyến Hà Nội nạp từ `moto_nav/data/hanoi_lanes.json`
- `K`: Đổi nhanh các mẫu biển tốc độ & camera/biển cảnh báo (`50 km/h + Cam đèn đỏ + Vào KDC`, quá tốc độ `58/50 + Cam bắn tốc độ + Cấm XM`, `Đường sắt + Gờ giảm tốc`); dữ liệu offline tạo từ `build_tiles.py` (`signs_city.bin` + `--extra-signs`)
- `ĐÊM/NẮNG` (`T`), `CHẾ ĐỘ` (`M`), `CHỤP PNG` (`S`), `DỪNG / CHẠY` (`Space`)

Phần cứng ESP32:
- **ESP32-C3 (`GPIO 9`)**: nhấn 1 lần = Zoom In, nhấn đúp = Zoom Out, nhấn 3 lần = Auto Zoom, giữ ≥0.85s = đổi Đêm/Nắng.
- **ESP32-S3 (`GPIO 6` / `GPIO 7` / `GPIO 0`)**: nút `ZOOM+` / `ZOOM-` riêng (giữ = Auto Zoom / North-Up), `GPIO 0` đổi chế độ & theme.

## So sánh Routing Goong vs Google Routes
1. Sao chép `moto_nav/tools/.env.example` thành `moto_nav/tools/.env` và điền `GOONG_API_KEY` / `GOOGLE_MAPS_API_KEY`.
2. Chạy:
   ```bat
   python moto_nav\tools\bench_routing.py
   ```
   (Bỏ trống key hoặc thêm `--sample` để xuất bản đồ HTML đối chiếu mẫu offline tại `moto_nav/tests/out/bench_report.html`.)

## Tiền xử lý bản đồ `.osm.pbf` → `.mnav`
```bat
python moto_nav\tools\build_tiles.py --pbf vietnam.osm.pbf --out moto_nav\tests\out\city.mnav --stats
```

## Firmware ESP32-C3 / ESP32-S3 (chỉ nạp khi đã tháo dây CAN khỏi GPIO 5/6)
```bat
pio run -d moto_nav\firmware -e esp32c3_st7789
pio run -d moto_nav\firmware -e esp32s3_amoled
```
Chế độ soi màn hình C3 không cần LCD vật lý (USB CDC mirror):
```bat
moto_nav\build\sim_pc.exe --usb-mirror COM6
```
(Gửi ký tự `M` qua serial để bật/tắt luồng dải RGB565.)

## App iOS Companion M2 (`moto_nav/mobile_app/`)
- Chạy bộ kiểm thử TypeScript + TCP E2E trực tiếp với `sim_pc.exe` trên Windows (Node.js 22+, không cần `npm install`):
  ```bat
  node moto_nav\mobile_app\tests\test_mobile_core.mjs
  ```
- Hướng dẫn build `.ipa` không cần Mac qua GitHub Actions + cài lên iPhone từ Windows (`Sideloadly` / `zsign` + `pymobiledevice3`) xem tại `moto_nav/mobile_app/SIGN_AND_INSTALL_WINDOWS.md`.

## Nguồn dữ liệu
- Bản đồ: © OpenStreetMap contributors, giấy phép ODbL (openstreetmap.org/copyright)
- Biển báo: Mapillary, giấy phép CC BY-SA 4.0 (mapillary.com)
