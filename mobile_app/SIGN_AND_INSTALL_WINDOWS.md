# Cài đặt & Phát triển MotoNav iOS từ Windows (Không cần máy Mac)

Ứng dụng `moto_nav/mobile_app/` dùng **Expo Development Build + Native Module Swift mỏng** ([MotoNavNativeModule.swift](file:///f:/AI%20Coding/ev%20bike/moto_nav/mobile_app/modules/motonav-native/ios/MotoNavNativeModule.swift)) nên build được file `.ipa` trên GitHub Actions (`macos-15`) mà không cần Mac. Có 2 kiểu build:

- **Release** (mặc định, tự chạy khi push `mobile_app/` lên `main`): app chạy độc lập, dùng để đi đường. Sửa code TypeScript thì phải build lại.
- **Debug**: chỉ cần build 1 lần, sau đó sửa TypeScript trên Windows là app **Hot Reload qua Wi-Fi** (xem Bước 3).

---

## Bước 1 — Build `.ipa` không cần Mac bằng GitHub Actions

1. Đẩy thư mục `moto_nav/` lên GitHub repository của bạn (có thể repo private).
2. Vào tab **Actions → Build MotoNav iOS Dev Client (.ipa) → Run workflow**, chọn `Release` hoặc `Debug`.
3. Đợi ~8–12 phút xong, tải artifact **`motonav-ios-unsigned-ipa`** về Windows, giải nén ra `MotoNav-Release-unsigned.ipa` (hoặc `MotoNav-Debug-unsigned.ipa`).

---

## Bước 2 — Ký & cài sang iPhone từ Windows

Chọn **1 trong 2 cách**:

### Cách A (Dễ nhất, GUI): Sideloadly
1. Cắm iPhone vào PC bằng cáp Lightning/USB-C, tin cậy máy tính.
2. Mở **Sideloadly**, kéo thả `MotoNav-Release-unsigned.ipa` vào, nhập Apple ID miễn phí (hoặc tài khoản Developer) và nhấn **Start**.
3. Trên iPhone vào **Cài đặt → Cài đặt chung → VPN & Quản lý thiết bị → Tin cậy**.
4. Nếu dùng iOS 16+, bật **Chế độ nhà phát triển (Developer Mode)** trong **Quyền riêng tư & Bảo mật**.

### Cách B (Dòng lệnh tự động): `zsign` + `pymobiledevice3`
```bat
:: Ký đè bằng chứng chỉ Developer / P12 nếu đã xuất từ tài khoản Apple Dev
zsign -k cert.p12 -p <mat_khau_p12> -m motonav.mobileprovision -o MotoNav-signed.ipa MotoNav-Release-unsigned.ipa

:: Cài trực tiếp qua USB và theo dõi syslog iPhone trên Windows
pymobiledevice3 apps install MotoNav-signed.ipa
pymobiledevice3 syslog live --match MotoNav
```

---

## Bước 3 — Vòng lặp phát triển 1 giây (Hot Reload trên Windows, cần bản Debug)

1. Mở terminal tại `moto_nav/mobile_app/`:
   ```bat
   npm install
   npx expo start --dev-client
   ```
2. iPhone và PC chung Wi-Fi → mở app **MotoNav** trên iPhone → quét QR hoặc chọn Metro server của PC.
3. Mở song song giả lập trên PC:
   ```bat
   moto_nav\build\sim_pc.exe --port 9021
   ```
4. Trong app MotoNav trên iPhone, mở **Cài đặt** (nút bánh răng) → **Cách kết nối: Wi-Fi (giả lập)**, nhập IP LAN Windows (`ipconfig`), cổng `9021`, bấm **Xong** rồi **Kết nối** để kiểm tra trực tiếp luồng `Protocol v2.1` từ iPhone thật sang `sim_pc.exe`.

---

## Bước 4 — Checklist nghiệm thu M2 ngoài đường (iPhone trong túi quần)

1. **Test A/B `activityType`** (Cài đặt → GPS → **Kiểu bám đường**):
   - Chạy thử 15 phút với **Xe máy, ngõ nhỏ** (`.otherNavigation`, mặc định) vào hẻm nhỏ Hà Nội, rồi đổi sang **Ô tô, đường lớn** (`.automotiveNavigation`) xem Apple có tự kéo chấm GPS ra đường lớn hay không.
2. **Test chạy nền khóa màn hình 60–120 phút**:
   - Chọn **Cách kết nối: Bluetooth (xe)**, kết nối với ESP32-C3 (đã xác nhận tháo dây CAN GPIO 5/6 trước khi test thực tế), bấm khóa màn hình, đút túi quần sau.
   - Đạt chuẩn nếu **không bị iOS jetsam giết** (footprint nền `< 40 MB`), **Trễ vị trí lớn nhất** (Cài đặt → Thông số kỹ thuật) giữ ~1–2 giây, và khi tắt/bật lại nguồn ESP32-C3 thì iPhone **tự nối lại BLE ngay** nhờ lệnh `connect(peripheral)` treo.
