#include <cassert>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../core/band_renderer.hpp"
#include "../core/dead_reckoning.hpp"
#include "../core/fixed_math.hpp"
#include "../core/font_vn.hpp"
#include "../core/hud_240x320.hpp"
#include "../core/map_state.hpp"
#include "../core/moto_nav_engine.hpp"
#include "../protocol/byte_io.hpp"
#include "../protocol/crc16.hpp"
#include "../protocol/protocol_v2.hpp"
#include "png_writer.hpp"

using namespace motonav;

namespace {

int g_tests_run = 0;
int g_tests_failed = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        ++g_tests_run;                                                                      \
        if (!(cond)) {                                                                      \
            ++g_tests_failed;                                                               \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                                   \
    } while (0)

std::vector<uint8_t> hex_to_bytes(const std::string& hex) {
    std::vector<uint8_t> out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        unsigned v = 0;
        std::sscanf(hex.c_str() + i, "%2x", &v);
        out.push_back(static_cast<uint8_t>(v));
    }
    return out;
}

std::string extract_json_field(const std::string& json, const std::string& section, const std::string& key) {
    const size_t sec_pos = json.find("\"" + section + "\"");
    if (sec_pos == std::string::npos) return "";
    const size_t key_pos = json.find("\"" + key + "\"", sec_pos);
    if (key_pos == std::string::npos) return "";
    const size_t colon = json.find(':', key_pos);
    if (colon == std::string::npos) return "";
    const size_t q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos) return "";
    const size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return "";
    return json.substr(q1 + 1, q2 - q1 - 1);
}

void test_byte_io_and_crc() {
    const uint8_t sample[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(crc16_ccitt(sample, sizeof(sample)) == 0x29B1u);

    uint8_t buf[6] = {};
    ByteWriter w(buf, sizeof(buf));
    CHECK(w.write_u16(0x1234u));
    CHECK(w.write_i32(-0x01020304));
    CHECK(w.ok());
    CHECK(!w.write_u8(1u)); // overflow must fail cleanly
    CHECK(!w.ok());

    ByteReader r(buf, sizeof(buf));
    CHECK(r.read_u16() == 0x1234u);
    CHECK(r.read_i32() == -0x01020304);
    CHECK(r.ok() && r.remaining() == 0u);
    (void)r.read_u8();
    CHECK(!r.ok());
}

void test_fixed_math_and_coords() {
    // Negative & boundary coordinates
    CHECK(floor_div_512(0) == 0);
    CHECK(floor_div_512(511) == 0);
    CHECK(floor_div_512(512) == 1);
    CHECK(floor_div_512(-1) == -1);
    CHECK(floor_div_512(-512) == -1);
    CHECK(floor_div_512(-513) == -2);

    // Tile local coords must allow exact 0..512 inclusive
    CHECK(tile_local_coord(512, floor_div_512(511)) == 512);
    CHECK(tile_local_coord(-512, floor_div_512(-512)) == 0);
    CHECK(tile_local_coord(-1, floor_div_512(-1)) == 511);

    // Fixed-point sin/cos & atan2
    CHECK(sin_q15(0) == 0);
    CHECK(cos_q15(0) == 32767);
    CHECK(sin_q15(9000) == 32767);
    CHECK(cos_q15(9000) == 0);
    CHECK(sin_q15(18000) == 0);
    CHECK(cos_q15(18000) == -32767);
    CHECK(sin_q15(27000) == -32767);
    CHECK(atan2_cdeg(0, 100) == 0u);
    CHECK(atan2_cdeg(100, 0) == 9000u);
    CHECK(atan2_cdeg(0, -100) == 18000u);
    CHECK(atan2_cdeg(-100, 0) == 27000u);
    CHECK(angle_diff_cdeg(100, 35900) == 200);
    CHECK(angle_diff_cdeg(35900, 100) == -200);
}

void test_golden_packets(const std::string& golden_path) {
    std::ifstream ifs(golden_path);
    CHECK(ifs.good());
    if (!ifs.good()) return;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    const std::string json = ss.str();

    struct VecOut {
        std::vector<ParsedMessage> msgs;
        std::vector<std::vector<uint8_t>> payloads;
    } out;

    auto cb = [](const ParsedMessage& m, void* ctx) noexcept {
        auto* o = static_cast<VecOut*>(ctx);
        o->msgs.push_back(m);
        if (m.body && m.body_len > 0u) {
            o->payloads.emplace_back(m.body, m.body + m.body_len);
        } else {
            o->payloads.emplace_back();
        }
    };

    auto check_roundtrip = [&](const char* name, auto fn) {
        const auto body_exp = hex_to_bytes(extract_json_field(json, name, "body_hex"));
        const auto frames_exp = hex_to_bytes(extract_json_field(json, name, "frames_hex"));
        CHECK(!body_exp.empty() && !frames_exp.empty());

        out.msgs.clear();
        out.payloads.clear();
        FrameStreamParser parser;
        // Feed byte-by-byte and irregular chunks to exercise stream boundaries
        for (size_t i = 0; i < frames_exp.size(); i += 7) {
            const size_t n = (i + 7 <= frames_exp.size()) ? 7 : (frames_exp.size() - i);
            parser.feed(frames_exp.data() + i, n, cb, &out);
        }
        CHECK(out.msgs.size() == 1u);
        if (out.msgs.size() != 1u) return;
        CHECK(out.msgs[0].status == ACK_OK);
        CHECK(out.payloads[0] == body_exp);
        fn(out.msgs[0], out.payloads[0], frames_exp);
    };

    check_roundtrip("hello", [&](const ParsedMessage& m, const std::vector<uint8_t>& body, const std::vector<uint8_t>& exp_frames) {
        HelloMsg h{};
        CHECK(decode_hello(body.data(), body.size(), h));
        CHECK(h.proto_ver == 2u && h.dataset_ver == 20261217u);
        uint8_t re_body[32], re_frames[64];
        const size_t bl = encode_hello(h, re_body, sizeof(re_body));
        const size_t fl = encode_frames(m.type, m.seq, re_body, bl, re_frames, sizeof(re_frames));
        CHECK(fl == exp_frames.size());
        CHECK(std::memcmp(re_frames, exp_frames.data(), fl) == 0);
    });

    check_roundtrip("maneuver", [&](const ParsedMessage& m, const std::vector<uint8_t>& body, const std::vector<uint8_t>& exp_frames) {
        ManeuverMsg man{};
        CHECK(decode_maneuver(body.data(), body.size(), man));
        CHECK(std::string(man.street) == "ĐƯỜNG NGUYỄN HỮU CẢNH");
        CHECK(man.s_turn_dm == 1500u);
        uint8_t re_body[128], re_frames[256];
        const size_t bl = encode_maneuver(man, re_body, sizeof(re_body));
        const size_t fl = encode_frames(m.type, m.seq, re_body, bl, re_frames, sizeof(re_frames));
        CHECK(fl == exp_frames.size() && std::memcmp(re_frames, exp_frames.data(), fl) == 0);
    });

    check_roundtrip("maneuver_mtu20", [&](const ParsedMessage& m, const std::vector<uint8_t>& body, const std::vector<uint8_t>& exp_frames) {
        CHECK(m.frag_total >= 3u); // fragmented at 16B payload for 20B MTU
        ManeuverMsg man{};
        CHECK(decode_maneuver(body.data(), body.size(), man));
        CHECK(std::string(man.street) == "ĐƯỜNG NGUYỄN HỮU CẢNH");
        uint8_t re_frames[256];
        const size_t fl = encode_frames(m.type, m.seq, body.data(), body.size(), re_frames, sizeof(re_frames), 16u);
        CHECK(fl == exp_frames.size() && std::memcmp(re_frames, exp_frames.data(), fl) == 0);
    });

    check_roundtrip("pose_vn", [&](const ParsedMessage& m, const std::vector<uint8_t>& body, const std::vector<uint8_t>& exp_frames) {
        PoseMsg p{};
        CHECK(decode_pose(body.data(), body.size(), p));
        CHECK(p.x > 20000000 && p.y > 2000000);
        CHECK(floor_div_512(p.x) == 46399);
        uint8_t re_body[32], re_frames[64];
        const size_t bl = encode_pose(p, re_body, sizeof(re_body));
        const size_t fl = encode_frames(m.type, m.seq, re_body, bl, re_frames, sizeof(re_frames));
        CHECK(fl == exp_frames.size() && std::memcmp(re_frames, exp_frames.data(), fl) == 0);
    });

    check_roundtrip("pose_neg", [&](const ParsedMessage&, const std::vector<uint8_t>& body, const std::vector<uint8_t>&) {
        PoseMsg p{};
        CHECK(decode_pose(body.data(), body.size(), p));
        CHECK(p.x == -513 && p.y == -1);
        CHECK(floor_div_512(p.x) == -2 && floor_div_512(p.y) == -1);
        CHECK(p.s_dm == 0xFFFFFFFFu);
    });

    check_roundtrip("route_chunk", [&](const ParsedMessage& m, const std::vector<uint8_t>& body, const std::vector<uint8_t>& exp_frames) {
        PointI32 pts[256];
        uint16_t rid = 0, cnt = 0;
        uint32_t s0 = 0;
        CHECK(decode_route_chunk(body.data(), body.size(), rid, s0, pts, 256u, cnt));
        CHECK(cnt == 130u);
        // Escape jump at i=5 (+180, -160) with zero cumulative drift afterwards
        CHECK(pts[5].x - pts[4].x == 180 && pts[5].y - pts[4].y == -160);
        CHECK(pts[129].x - pts[0].x == 180 + 128 * 8);
        CHECK(pts[129].y - pts[0].y == -160 + 128 * 4);
        uint8_t re_body[1024], re_frames[1200];
        const size_t bl = encode_route_chunk(rid, s0, pts, cnt, re_body, sizeof(re_body));
        const size_t fl = encode_frames(m.type, m.seq, re_body, bl, re_frames, sizeof(re_frames));
        CHECK(fl == exp_frames.size() && std::memcmp(re_frames, exp_frames.data(), fl) == 0);
    });

    check_roundtrip("tile_vn", [&](const ParsedMessage&, const std::vector<uint8_t>& body, const std::vector<uint8_t>&) {
        MapState ms;
        ms.reset(1u);
        CHECK(ms.ingest_tile(body.data(), body.size()));
        CHECK(ms.find_tile(46399, 4717) != nullptr);
    });

    check_roundtrip("tile_neg", [&](const ParsedMessage&, const std::vector<uint8_t>& body, const std::vector<uint8_t>&) {
        MapState ms;
        ms.reset(1u);
        CHECK(ms.ingest_tile(body.data(), body.size()));
        CHECK(ms.find_tile(-2, -1) != nullptr);
    });

    check_roundtrip("trip_clock", [&](const ParsedMessage&, const std::vector<uint8_t>& body, const std::vector<uint8_t>&) {
        TripClockMsg tc{};
        CHECK(decode_trip_clock(body.data(), body.size(), tc));
        CHECK(tc.rem_dist_m == 2350u && tc.eta_min == 8u && tc.phone_bat == 78u && tc.screen_mode == 1u);
    });

    check_roundtrip("view_cfg", [&](const ParsedMessage&, const std::vector<uint8_t>& body, const std::vector<uint8_t>&) {
        ViewCfgMsg vc{};
        CHECK(decode_view_cfg(body.data(), body.size(), vc));
        CHECK(vc.theme == 1u && vc.brightness == 90u);
    });

    check_roundtrip("traffic_sign", [&](const ParsedMessage& m, const std::vector<uint8_t>& body, const std::vector<uint8_t>& exp_frames) {
        TrafficSignMsg ts{};
        CHECK(decode_traffic_sign(body.data(), body.size(), ts));
        CHECK(ts.speed_limit_kmh == 50u && (ts.limit_flags & SIGN_LIMIT_RESIDENTIAL) != 0u);
        CHECK((ts.limit_flags & SIGN_LIMIT_OVERSPEED) != 0u && ts.alert_count == 2u);
        CHECK(ts.alerts[0].sign_type == SIGN_CAM_RED_LIGHT && ts.alerts[0].dist_m == 220u && ts.alerts[0].s_alert_dm == 4200u);
        CHECK(ts.alerts[1].sign_type == SIGN_ENTER_KDC && ts.alerts[1].dist_m == 140u && ts.alerts[1].s_alert_dm == 3400u);
        uint8_t re_body[40], re_frames[64];
        const size_t bl = encode_traffic_sign(ts, re_body, sizeof(re_body));
        const size_t fl = encode_frames(m.type, m.seq, re_body, bl, re_frames, sizeof(re_frames));
        CHECK(fl == exp_frames.size() && std::memcmp(re_frames, exp_frames.data(), fl) == 0);
    });

    check_roundtrip("lane_info", [&](const ParsedMessage& m, const std::vector<uint8_t>& body, const std::vector<uint8_t>& exp_frames) {
        LaneInfoMsg li{};
        CHECK(decode_lane_info(body.data(), body.size(), li));
        CHECK(li.count == 4u && (li.flags & LANE_FLAG_DIVIDER) != 0u);
        CHECK((li.lanes[0] & LANE_FORBID_MOTO) != 0u && (li.lanes[1] & LANE_FORBID_MOTO) != 0u);
        CHECK((li.lanes[2] & LANE_FORBID_MOTO) == 0u && (li.lanes[3] & LANE_DIR_RIGHT) != 0u);
        uint8_t re_body[16], re_frames[32];
        const size_t bl = encode_lane_info(li, re_body, sizeof(re_body));
        const size_t fl = encode_frames(m.type, m.seq, re_body, bl, re_frames, sizeof(re_frames));
        CHECK(fl == exp_frames.size() && std::memcmp(re_frames, exp_frames.data(), fl) == 0);
    });

    check_roundtrip("status", [&](const ParsedMessage&, const std::vector<uint8_t>& body, const std::vector<uint8_t>&) {
        StatusMsg st{};
        CHECK(decode_status(body.data(), body.size(), st));
        CHECK(st.w == 240u && st.h == 320u && st.cache_epoch == 0xA1B2C3D4u);
    });

    check_roundtrip("ack", [&](const ParsedMessage&, const std::vector<uint8_t>& body, const std::vector<uint8_t>&) {
        AckMsg a{};
        CHECK(decode_ack(body.data(), body.size(), a));
        CHECK(a.type == static_cast<uint8_t>(MsgType::TILE) && a.seq == 42u && a.status == ACK_OK);
    });

    check_roundtrip("telemetry", [&](const ParsedMessage&, const std::vector<uint8_t>& body, const std::vector<uint8_t>&) {
        TelemetryMsg tm{};
        CHECK(decode_telemetry(body.data(), body.size(), tm));
        CHECK(tm.can_speed_cmps == 1111u && tm.soc_pct == 82u);
    });

    // Corrupted CRC must yield ACK_CRC_ERR and NOT corrupt existing active tile
    auto tile_frames = hex_to_bytes(extract_json_field(json, "tile_vn", "frames_hex"));
    MotoNavEngine eng;
    eng.init(HW_PC_SIM, 240, 320, CAP_NONE, 99u);
    eng.ingest_rx_bytes(tile_frames.data(), tile_frames.size());
    eng.process_rx(100u);
    CHECK(eng.rx_msgs_ok() == 1u);
    CHECK(eng.state().find_tile(46399, 4717) != nullptr);

    // Flip 1 bit in payload and resend as seq 77 -> must fail CRC and increment rx_msgs_err
    tile_frames[1] = 77u;
    tile_frames[6] ^= 0x01u;
    eng.ingest_rx_bytes(tile_frames.data(), tile_frames.size());
    eng.process_rx(200u);
    CHECK(eng.rx_msgs_err() == 1u);
    CHECK(eng.state().find_tile(46399, 4717) != nullptr);
}

void test_lru_tile_eviction() {
    MapState ms;
    ms.reset(1u);
    // Build minimal valid 0x04 tile bodies for 10 distinct tiles (LRU cap = 9)
    for (int32_t t = 0; t < 10; ++t) {
        uint8_t buf[32];
        ByteWriter w(buf, sizeof(buf));
        w.write_i32(t);
        w.write_i32(0);
        w.write_u8(1u); // 1 poly
        w.write_u8(0u); // 0 label
        w.write_u8(0x01u); // class 1
        w.write_u8(2u);    // 2 verts
        w.write_u16(0u);
        w.write_u16(0u);
        w.write_i8(50);
        w.write_i8(50);
        CHECK(ms.ingest_tile(buf, w.pos()));
    }
    CHECK(ms.find_tile(0, 0) == nullptr); // evicted oldest
    for (int32_t t = 1; t < 10; ++t) {
        CHECK(ms.find_tile(t, 0) != nullptr);
    }
}

void test_vietnamese_fonts() {
    const char* s1 = "ĐƯỜNG NGUYỄN HỮU CẢNH";
    const char* s2 = "Hẻm 123/4 Ấp…";
    const int w22 = measure_text_px(kFontVn22, s1, std::strlen(s1));
    const int w16 = measure_text_px(kFontVn16, s2, std::strlen(s2));
    CHECK(w22 > 180 && w22 < 400);
    CHECK(w16 > 60 && w16 < 200);
    CHECK(find_glyph(kFontVn22, 0x1EE8u)->cp == 0x1EE8u); // Ứ
    CHECK(find_glyph(kFontVn16, 0x2026u)->cp == 0x2026u); // …
    CHECK(find_glyph(kFontHud44, '5')->cp == '5');
}

void test_display_hud() {
    // Parked-screen headings use a font that only holds their own letters
    for (const char* t : {"MotoNav", "Hôm nay đi đâu?", "Đang chờ GPS", "Mất tín hiệu", "Đã đến nơi"}) {
        for (const char *p = t, *end = t + std::strlen(t); p < end;) {
            const uint32_t cp = utf8_next(p, end);
            CHECK(find_glyph(kFontSerif28, cp)->cp == cp);
        }
    }

    static MotoNavEngine eng;
    for (const int size : {240, 466}) {
        const int height = (size == 240) ? 320 : 466;
        eng.init(HW_PC_SIM, size, height, CAP_NONE, 1u);
        MapState& st = eng.mutable_state();
        CHECK(eng.tick_and_prepare(500u).clock_min == 65535u); // no time from the phone yet

        st.trip.now_min = 23u * 60u + 59u;
        st.trip.eta_min = 11u;
        st.trip.rem_dist_m = 3400u;
        st.trip.screen_mode = 1u;
        st.has_trip = true;
        st.trip_rx_ms = 1000u;
        st.maneuver.type = MAN_UTURN_LEFT;
        st.maneuver.next_type = MAN_ROUNDABOUT;
        st.maneuver.s_turn_dm = 1000u;
        st.maneuver.s_next_dm = 1500u;
        std::snprintf(st.maneuver.street, sizeof(st.maneuver.street), "Rẽ trái vào Phố Phan Đình Phùng kéo dài");
        st.has_maneuver = true;
        st.pose.flags = FLAG_GPS_OK | FLAG_HAS_ROUTE;
        st.pose.s_dm = 0xFFFFFFFFu;
        st.has_pose = true;
        st.pose_rx_ms = 1000u;
        eng.tick_and_prepare(1000u);
        CHECK(eng.last_display_pose().dist_to_turn_m == kDistUnknown); // not "0 m" before the route is matched
        st.pose.s_dm = 150u;
        eng.tick_and_prepare(1000u);
        CHECK(eng.last_display_pose().dist_to_turn_m == 85u);

        LaneInfoMsg lm{};
        lm.count = 3u;
        lm.flags = LANE_FLAG_DIVIDER;
        lm.dist_m = 120u;
        lm.lanes[0] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO;
        lm.lanes[1] = LANE_DIR_LEFT | LANE_DIR_UTURN;
        lm.lanes[2] = LANE_DIR_STRAIGHT | LANE_DIR_RIGHT | LANE_RECOMMENDED;
        eng.set_lane_info(lm);
        TrafficSignMsg ts{};
        ts.speed_limit_kmh = 50u;
        ts.alert_count = 1u;
        ts.alerts[0].sign_type = SIGN_CAM_SPEED;
        ts.alerts[0].s_alert_dm = 0xFFFFFFFFu;
        ts.alerts[0].dist_m = 140u;
        eng.set_traffic_sign(ts);

        // Every shape must come out the same however the screen is cut into bands
        std::vector<uint16_t> whole(static_cast<size_t>(size * height)), bands(whole.size());
        for (uint8_t mode = 0u; mode <= 3u; ++mode) {
            st.trip.screen_mode = mode;
            eng.tick_and_prepare(1000u);
            eng.render_band(0, height, whole.data(), false);
            for (int y = 0; y < height; y += 7) {
                eng.render_band(y, (y + 7 <= height) ? 7 : height - y, bands.data() + y * size, false);
            }
            CHECK(whole == bands);
        }

        CHECK(eng.scene().clock_min == 1439u);
        eng.tick_and_prepare(1000u + 29000u);
        CHECK(!eng.scene().signal_lost);
        eng.tick_and_prepare(1000u + 120000u); // phone gone: say so, and keep the clock running past midnight
        CHECK(eng.scene().signal_lost && !eng.last_display_pose().valid);
        CHECK(eng.scene().clock_min == 1u);
    }
}

void test_dead_reckoning_and_can() {
    MapState ms;
    ms.reset(1u);
    ms.hello.cos_lat0_q15 = 32768u; // cos=1.0 so 1 unit = 0.5m = 5 dm exactly
    ms.has_hello = true;

    // L-shaped route: (0,0) -> (0, 200) [100m North] -> (200, 200) [100m East]
    PointI32 pts[3] = {{0, 0}, {0, 200}, {200, 200}};
    uint8_t rbuf[64];
    const size_t rlen = encode_route_chunk(5u, 0u, pts, 3u, rbuf, sizeof(rbuf));
    CHECK(ms.ingest_route_chunk(rbuf, rlen));
    CHECK(ms.route.verts[1].s_dm == 1000u);
    CHECK(ms.route.verts[2].s_dm == 2000u);

    ms.maneuver.route_id = 5u;
    ms.maneuver.s_turn_dm = 1000u; // turn at 100m
    ms.maneuver.type = MAN_RIGHT;
    ms.has_maneuver = true;

    ms.pose.x = 0;
    ms.pose.y = 180; // s = 900 dm (90m)
    ms.pose.s_dm = 900u;
    ms.pose.heading_cdeg = 0u;
    ms.pose.speed_cmps = 1000u; // 10 m/s = 100 dm/s
    ms.pose.flags = FLAG_GPS_OK | FLAG_SNAPPED | FLAG_HAS_ROUTE;
    ms.has_pose = true;
    ms.pose_rx_ms = 1000u;

    DeadReckoning dr;
    DisplayPose d0 = dr.update(ms, 1000u);
    CHECK(d0.dist_to_turn_m == 10u);

    // At +500ms, DR advances 5m along route (s = 950 dm) -> still before corner
    DisplayPose d1 = dr.update(ms, 1500u);
    CHECK(d1.s_cur_dm == 950u);
    CHECK(d1.dist_to_turn_m == 5u);
    CHECK(d1.y_q4 == 190 * 16);

    // At +1500ms, DR advances max 1.0s = 10m -> s = 1000 dm (right at corner)
    DisplayPose d2 = dr.update(ms, 2500u);
    CHECK(d2.s_cur_dm == 1000u);
    CHECK(d2.dist_to_turn_m == 0u);
    CHECK(d2.is_stale == false);

    // Moving: stale >3.5s and lost >5s
    CHECK(!dr.update(ms, 3100u).is_stale);
    DisplayPose d3 = dr.update(ms, 4600u);
    CHECK(d3.is_stale && !d3.gps_lost);
    DisplayPose d4 = dr.update(ms, 6200u);
    CHECK(d4.gps_lost);

    // CAN speed precedence < 200ms
    ms.telemetry.can_speed_cmps = 1500u;
    ms.has_telemetry = true;
    ms.telemetry_rx_ms = 6100u;
    CHECK(DeadReckoning::fused_speed(ms, 6200u).src == SpeedSample::Src::CAN);
    CHECK(DeadReckoning::fused_speed(ms, 6200u).cm_s == 1500u);
    CHECK(DeadReckoning::fused_speed(ms, 6400u).src == SpeedSample::Src::PHONE);

    // Stopped locks DR
    ms.pose.flags = FLAG_GPS_OK | FLAG_SNAPPED | FLAG_HAS_ROUTE | FLAG_STOPPED;
    ms.pose.s_dm = 1100u;
    ms.pose_rx_ms = 7000u;
    dr.on_new_pose(ms, 7000u);
    DisplayPose ds = dr.update(ms, 7500u);
    CHECK(ds.stopped && ds.s_cur_dm == 1100u && ds.speed_cmps == 0u);

    // Stationary iOS updates can pause 5-15s without being lost GPS
    ms.pose.flags = FLAG_GPS_OK | FLAG_STOPPED;
    ms.pose_rx_ms = 10000u;
    dr.on_new_pose(ms, 10000u);
    DisplayPose ds15 = dr.update(ms, 25000u);
    CHECK(!ds15.is_stale && !ds15.gps_lost);
    DisplayPose ds25 = dr.update(ms, 35000u);
    CHECK(ds25.is_stale && !ds25.gps_lost);
    DisplayPose ds50 = dr.update(ms, 60000u);
    CHECK(ds50.gps_lost);

    // TRIP_CLOCK screen_mode = 0xFE requests Wi-Fi OTA once and preserves previous screen_mode
    MotoNavEngine eng;
    eng.init(HW_ESP32_C3, 240, 320, CAP_NONE, 42u);
    uint8_t body[16];
    uint8_t wire[32];
    TripClockMsg t1{500u, 10u, 600u, 80u, 2u};
    size_t blen = encode_trip_clock(t1, body, sizeof(body));
    size_t wlen = encode_frames(static_cast<uint8_t>(MsgType::TRIP_CLOCK), 1u, body, blen, wire, sizeof(wire));
    eng.ingest_rx_bytes(wire, wlen);
    eng.process_rx(1000u);
    CHECK(eng.state().trip.screen_mode == 2u && !eng.consume_ota_request());

    TripClockMsg t_ota{0u, 0u, 600u, 255u, 0xFEu};
    blen = encode_trip_clock(t_ota, body, sizeof(body));
    wlen = encode_frames(static_cast<uint8_t>(MsgType::TRIP_CLOCK), 2u, body, blen, wire, sizeof(wire));
    eng.ingest_rx_bytes(wire, wlen);
    eng.process_rx(1100u);
    CHECK(eng.state().trip.screen_mode == 2u);
    CHECK(eng.consume_ota_request());
    CHECK(!eng.consume_ota_request());

    // render_ota_band draws both background and foreground pixels
    std::vector<uint16_t> ota_fb(240u * 320u, 0u);
    for (int y = 0; y < 320; y += 32) {
        render_ota_band(240, 320, 0u, "Nạp OTA Wi-Fi", "Wi-Fi: MotoNav-OTA", "MK: 12345678", 55, y, 32, ota_fb.data() + y * 240, false);
    }
    uint16_t pmin = 0xFFFFu, pmax = 0u;
    for (uint16_t p : ota_fb) {
        if (p < pmin) pmin = p;
        if (p > pmax) pmax = p;
    }
    CHECK(pmin != pmax);
}

void test_band_render_and_png(const std::string& out_dir) {
    MotoNavEngine eng;
    eng.init(HW_PC_SIM, 240, 320, CAP_NONE, 1u);

    const int32_t x0 = 23756500;
    const int32_t y0 = 2415200;
    const int32_t tx = floor_div_512(x0);
    const int32_t ty = floor_div_512(y0);
    const int32_t lx = tile_local_coord(x0, tx);
    const int32_t ly = tile_local_coord(y0, ty);

    // Build tile with alleys, main road, and Vietnamese label
    uint8_t tbuf[512];
    ByteWriter tw(tbuf, sizeof(tbuf));
    tw.write_i32(tx);
    tw.write_i32(ty);
    tw.write_u8(3u); // 3 polylines
    tw.write_u8(1u); // 1 label
    // Main road (class 3)
    tw.write_u8(pack_tile_poly_hdr(TilePolyHdr{3u, true, false, false, false}));
    tw.write_u8(2u);
    tw.write_u16(static_cast<uint16_t>(lx));
    tw.write_u16(0u);
    tw.write_u8(0x80u);
    tw.write_i16(static_cast<int16_t>(lx));
    tw.write_i16(512);
    // Cross alley (class 0)
    tw.write_u8(pack_tile_poly_hdr(TilePolyHdr{0u, false, false, false, false}));
    tw.write_u8(2u);
    tw.write_u16(0u);
    tw.write_u16(static_cast<uint16_t>(ly));
    tw.write_u8(0x80u);
    tw.write_i16(512);
    tw.write_i16(static_cast<int16_t>(ly));
    // No-moto overpass (class 3, bridge, no_moto)
    tw.write_u8(pack_tile_poly_hdr(TilePolyHdr{3u, true, true, false, true}));
    tw.write_u8(2u);
    tw.write_u16(20u);
    tw.write_u16(420u);
    tw.write_u8(0x80u);
    tw.write_i16(490);
    tw.write_i16(380);
    // Label
    const char* lbl = "Hẻm 123/4 Ấp…";
    tw.write_u16(static_cast<uint16_t>(lx));
    tw.write_u16(static_cast<uint16_t>(ly));
    tw.write_u8(static_cast<uint8_t>(std::strlen(lbl)));
    tw.write_bytes(reinterpret_cast<const uint8_t*>(lbl), std::strlen(lbl));
    CHECK(eng.mutable_state().ingest_tile(tbuf, tw.pos()));

    // Route
    PointI32 rpts[3] = {{x0, y0 - 80}, {x0, y0 + 160}, {x0 + 180, y0 + 160}};
    uint8_t rbuf[128];
    const size_t rlen = encode_route_chunk(1u, 0u, rpts, 3u, rbuf, sizeof(rbuf));
    CHECK(eng.mutable_state().ingest_route_chunk(rbuf, rlen));

    auto& st = eng.mutable_state();
    st.hello.cos_lat0_q15 = 32189u;
    st.has_hello = true;
    st.maneuver.route_id = 1u;
    st.maneuver.s_turn_dm = 1200u;
    st.maneuver.type = MAN_RIGHT;
    std::snprintf(st.maneuver.street, sizeof(st.maneuver.street), "%s", "ĐƯỜNG NGUYỄN HỮU CẢNH");
    st.maneuver.name_len = static_cast<uint8_t>(std::strlen(st.maneuver.street));
    st.has_maneuver = true;
    st.trip.rem_dist_m = 1850u;
    st.trip.now_min = 9 * 60 + 55;
    st.trip.phone_bat = 84u;
    st.trip.screen_mode = 1u;
    st.has_trip = true;

    st.pose.x = x0;
    st.pose.y = y0;
    st.pose.s_dm = 400u;
    st.pose.heading_cdeg = 0u;
    st.pose.speed_cmps = 972u; // 35 km/h
    st.pose.flags = FLAG_GPS_OK | FLAG_SNAPPED | FLAG_HAS_ROUTE;
    st.has_pose = true;
    st.pose_rx_ms = 1000u;

    uint16_t fb_native[240 * 320];
    uint16_t fb_swapped[240 * 320];
    eng.tick_and_prepare(1000u);
    for (int y = 0; y < 320; y += 32) {
        eng.render_band(y, 32, fb_native + y * 240, false);
        eng.render_band(y, 32, fb_swapped + y * 240, true);
    }
    // Verify swap_bytes identity
    for (int i = 0; i < 240 * 320; ++i) {
        CHECK(swap_rgb565(fb_native[i]) == fb_swapped[i]);
    }
    CHECK(write_rgb565_png((out_dir + "/unit_night.png").c_str(), fb_native, 240, 320, false));

    st.view_cfg.theme = 1u; // Sunlight
    eng.tick_and_prepare(1033u);
    for (int y = 0; y < 320; y += 32) {
        eng.render_band(y, 32, fb_native + y * 240, false);
    }
    CHECK(write_rgb565_png((out_dir + "/unit_sunlight.png").c_str(), fb_native, 240, 320, false));

    // Hardware map controls: zoom_in (60m), North-Up rotated chevron, pan + recenter
    st.view_cfg.theme = 0u;
    st.pose.flags = FLAG_GPS_OK; // unsnapped so free heading 45 deg drives chevron directly
    st.pose.heading_cdeg = 4500u; // NE 45 deg
    st.pose_rx_ms = 1066u;
    eng.zoom_in();
    eng.zoom_in();
    eng.zoom_in();
    CHECK(eng.state().view_cfg.zoom_mode == 1u); // 60 m max zoom in
    eng.toggle_north_up();
    CHECK(eng.state().north_up);
    eng.pan_screen(20, 15);
    CHECK(eng.state().pan_x_u != 0 || eng.state().pan_y_u != 0);
    // Run DR ticks so view_width_m settles to 60 m and heading converges to 4500 cdeg (45 deg)
    for (uint32_t t = 1066u; t <= 2600u; t += 33u) {
        eng.tick_and_prepare(t);
    }
    CHECK(eng.last_display_pose().view_width_m == 60u);
    CHECK(eng.scene().north_up && eng.scene().is_panned);
    CHECK(abs_i32(angle_diff_cdeg(eng.scene().veh_draw_hdg_cdeg, 4500)) <= 50);
    for (int y = 0; y < 320; y += 32) {
        eng.render_band(y, 32, fb_native + y * 240, false);
    }
    CHECK(write_rgb565_png((out_dir + "/unit_zoom_north.png").c_str(), fb_native, 240, 320, false));

    eng.zoom_out();
    CHECK(eng.state().view_cfg.zoom_mode == 2u); // 85 m
    eng.set_auto_zoom();
    CHECK(eng.state().view_cfg.zoom_mode == 0u);
    eng.recenter();
    CHECK(eng.state().pan_x_u == 0 && eng.state().pan_y_u == 0);
    eng.toggle_theme();
    CHECK(eng.state().view_cfg.theme == 1u);
    eng.cycle_screen_mode();
    CHECK(eng.state().trip.screen_mode == 2u);

    // Lane bar: 4 lanes (2 inner forbidden for motorcycles + yellow divider + 2 outer moto lanes)
    st.trip.screen_mode = 1u;
    st.view_cfg.theme = 0u;
    st.north_up = false;
    eng.recenter();
    eng.set_auto_zoom();
    LaneInfoMsg lm{};
    lm.count = 4u;
    lm.flags = LANE_FLAG_DIVIDER;
    lm.dist_m = 0u;
    lm.lanes[0] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO;
    lm.lanes[1] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO | LANE_BUS_BRT;
    lm.lanes[2] = LANE_DIR_STRAIGHT | LANE_RECOMMENDED | LANE_MOTO_ONLY;
    lm.lanes[3] = LANE_DIR_STRAIGHT | LANE_DIR_RIGHT | LANE_RECOMMENDED;
    eng.set_lane_info(lm);
    CHECK(eng.state().has_lane_info && eng.state().lane_info.count == 4u);
    eng.tick_and_prepare(2700u);
    for (int y = 0; y < 320; y += 32) {
        eng.render_band(y, 32, fb_native + y * 240, false);
    }
    CHECK(write_rgb565_png((out_dir + "/unit_lanes_night.png").c_str(), fb_native, 240, 320, false));

    st.view_cfg.theme = 1u;
    lm.dist_m = 120u;
    lm.lanes[0] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO | LANE_BUS_BRT;
    lm.lanes[1] = LANE_DIR_STRAIGHT;
    lm.lanes[2] = LANE_DIR_STRAIGHT | LANE_DIR_RIGHT | LANE_RECOMMENDED;
    lm.count = 3u;
    eng.set_lane_info(lm);
    eng.tick_and_prepare(2733u);
    for (int y = 0; y < 320; y += 32) {
        eng.render_band(y, 32, fb_native + y * 240, false);
    }
    CHECK(write_rgb565_png((out_dir + "/unit_lanes_sunlight.png").c_str(), fb_native, 240, 320, false));

    lm.count = 0u;
    eng.set_lane_info(lm);
    CHECK(!eng.state().has_lane_info);

    // Traffic sign validation, overspeed (> limit + 3), snapped countdown & >15m auto-hide
    TrafficSignMsg ts_bad{};
    const uint8_t bad_cnt[] = {50u, 0u, 4u}; // alert_count=4 > 3 must fail
    CHECK(!decode_traffic_sign(bad_cnt, sizeof(bad_cnt), ts_bad));
    const uint8_t bad_type[] = {50u, 0u, 1u, 0u, 0u, 100u, 0u, 0u, 0u, 0u, 0u}; // sign_type=0 invalid
    CHECK(!decode_traffic_sign(bad_type, sizeof(bad_type), ts_bad));
    const uint8_t bad_trunc[] = {50u, 0u, 1u, 1u, 0u}; // truncated alert
    CHECK(!decode_traffic_sign(bad_trunc, sizeof(bad_trunc), ts_bad));

    TrafficSignMsg ts0{};
    ts0.speed_limit_kmh = 0u;
    CHECK(!is_traffic_overspeed(ts0, 2000u)); // hidden speed sign never flags overspeed

    TrafficSignMsg ts{};
    ts.speed_limit_kmh = 50u;
    ts.limit_flags = SIGN_LIMIT_RESIDENTIAL | SIGN_LIMIT_VERIFIED;
    ts.alert_count = 2u;
    ts.alerts[0] = TrafficSignAlert{SIGN_CAM_RED_LIGHT, 0u, 220u, 4000u};
    ts.alerts[1] = TrafficSignAlert{SIGN_ENTER_KDC, 50u, 140u, 3200u};

    // 53 km/h (1472 cm/s) <= 50 + 3 -> NOT overspeed; 58 km/h (1611 cm/s) > 53 -> overspeed!
    CHECK(!is_traffic_overspeed(ts, 1472u));
    CHECK(is_traffic_overspeed(ts, 1611u));

    uint16_t d_out = 0u;
    CHECK(eval_traffic_alert_dist(ts.alerts[0], 1000u, d_out) && d_out == 300u); // 300.0 m ahead
    CHECK(eval_traffic_alert_dist(ts.alerts[0], 4000u, d_out) && d_out == 0u);   // right at camera
    CHECK(eval_traffic_alert_dist(ts.alerts[0], 4140u, d_out) && d_out == 0u);   // 14m past -> still visible
    CHECK(!eval_traffic_alert_dist(ts.alerts[0], 4151u, d_out));                 // >15m past -> auto-hide!

    // Render Night & Sunlight screenshots with speed limit 50, overspeed 58 km/h, 2 alert cards, AND 4-lane bar
    st.trip.screen_mode = 1u;
    st.pose.speed_cmps = 1611u; // 58 km/h
    st.pose.s_dm = 1800u;       // 220m before camera (s=4000), 140m before KDC (s=3200)
    st.pose.flags = FLAG_GPS_OK | FLAG_SNAPPED | FLAG_HAS_ROUTE;
    st.pose_rx_ms = 2800u;
    lm.count = 4u;
    lm.flags = LANE_FLAG_DIVIDER;
    lm.dist_m = 0u;
    lm.lanes[0] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO;
    lm.lanes[1] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO | LANE_BUS_BRT;
    lm.lanes[2] = LANE_DIR_STRAIGHT | LANE_RECOMMENDED | LANE_MOTO_ONLY;
    lm.lanes[3] = LANE_DIR_STRAIGHT | LANE_DIR_RIGHT | LANE_RECOMMENDED;
    eng.set_lane_info(lm);
    eng.set_traffic_sign(ts);

    st.view_cfg.theme = 0u;
    eng.tick_and_prepare(2800u); // (2800/400)&1 == 1 -> red overspeed blink frame
    for (int y = 0; y < 320; y += 32) {
        eng.render_band(y, 32, fb_native + y * 240, false);
    }
    CHECK(write_rgb565_png((out_dir + "/unit_signs_night.png").c_str(), fb_native, 240, 320, false));

    st.view_cfg.theme = 1u;
    eng.tick_and_prepare(3200u); // (3200/400)&1 == 0 -> white ring + red speed text frame
    for (int y = 0; y < 320; y += 32) {
        eng.render_band(y, 32, fb_native + y * 240, false);
    }
    CHECK(write_rgb565_png((out_dir + "/unit_signs_sunlight.png").c_str(), fb_native, 240, 320, false));
}

void test_audit_regressions() {
    // 1. Safe fixed-math bounds (INT32_MIN / isqrt edge cases)
    CHECK(abs_i32(INT32_MIN) == INT32_MAX);
    CHECK(isqrt32(0u) == 0u && isqrt32(1u) == 1u && isqrt32(2u) == 1u && isqrt32(3u) == 1u && isqrt32(4u) == 2u);
    CHECK(isqrt32(15u) == 3u && isqrt32(16u) == 4u && isqrt32(129600u) == 360u && isqrt32(UINT32_MAX) == 65535u);
    CHECK(isqrt64(0ull) == 0u && isqrt64(16ull) == 4u && isqrt64(UINT64_MAX) == 4294967295ULL);

    // 2. HELLO validation rejects bad proto_ver or zero cos_lat0_q15
    HelloMsg hm{};
    const uint8_t bad_ver[] = {1, 0, 0x20, 0x7E, 1, 0, 0, 0, 1, 0, 0, 0};
    CHECK(!decode_hello(bad_ver, sizeof(bad_ver), hm));
    const uint8_t zero_cos[] = {2, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    CHECK(!decode_hello(zero_cos, sizeof(zero_cos), hm));

    // 3. Atomic SpscByteRing::push (all-or-nothing)
    SpscByteRing<16> ring;
    uint8_t bulk10[10] = {1,2,3,4,5,6,7,8,9,10};
    CHECK(ring.push(bulk10, 10u) == 10u);
    CHECK(ring.push(bulk10, 10u) == 0u); // insufficient space -> must push 0 bytes cleanly
    uint8_t pop10[10] = {};
    CHECK(ring.pop(pop10, 10u) == 10u && pop10[9] == 10u);

    // 4. FrameStreamParser::reset() recovers cleanly after partial stream
    FrameStreamParser parser;
    const uint8_t partial_hdr[] = {static_cast<uint8_t>(MsgType::ROUTE_CHUNK), 9u, 0x10u, 64u}; // claims 64B body
    int seen_msgs = 0;
    auto cb = [](const ParsedMessage&, void* ctx) { (*static_cast<int*>(ctx))++; };
    parser.feed(partial_hdr, sizeof(partial_hdr), cb, &seen_msgs);
    parser.reset();
    uint8_t good_body[4], good_frame[16];
    const ViewCfgMsg vc{0u, 1u, 90u, 0u};
    const size_t bl = encode_view_cfg(vc, good_body, sizeof(good_body));
    const size_t fl = encode_frames(static_cast<uint8_t>(MsgType::VIEW_CFG), 1u, good_body, bl, good_frame, sizeof(good_frame));
    parser.feed(good_frame, fl, cb, &seen_msgs);
    CHECK(seen_msgs == 1);

    // 5. Chebyshev-farthest tile eviction prefers keeping nearby tiles over an old distant tile
    MapState ms;
    ms.reset(1u);
    ms.last_center_tx = 5;
    ms.last_center_ty = 0;
    ms.has_center_tile = true;
    auto make_tile = [](int32_t tx, int32_t ty, std::vector<uint8_t>& out) {
        out.resize(32);
        ByteWriter w(out.data(), out.size());
        w.write_i32(tx); w.write_i32(ty); w.write_u8(1u); w.write_u8(0u);
        w.write_u8(0x01u); w.write_u8(2u); w.write_u16(0u); w.write_u16(0u);
        w.write_i8(20); w.write_i8(20);
        out.resize(w.pos());
    };
    std::vector<uint8_t> tb;
    make_tile(100, 0, tb); // very far tile loaded first
    CHECK(ms.ingest_tile(tb.data(), tb.size()));
    for (int32_t tx = 1; tx <= 8; ++tx) { // fill remaining 8 slots near center (5,0)
        make_tile(tx, 0, tb);
        CHECK(ms.ingest_tile(tb.data(), tb.size()));
    }
    make_tile(5, 1, tb); // 10th tile near (5,0) -> MUST evict distant (100,0) even if touched more recently
    CHECK(ms.ingest_tile(tb.data(), tb.size()));
    CHECK(ms.find_tile(100, 0) == nullptr && ms.find_tile(1, 0) != nullptr && ms.find_tile(5, 1) != nullptr);

    // 6. TRIP_CLOCK sentinel 0xFF preserves hardware screen_mode + DR freezes on gps_lost + 8-lane & Mode 2 render
    MotoNavEngine eng;
    eng.init(HW_PC_SIM, 240, 320, CAP_NONE, 42u);
    eng.mutable_state().hello.cos_lat0_q15 = 32768u;
    eng.mutable_state().has_hello = true;
    eng.cycle_screen_mode(); // 0 -> 1
    eng.cycle_screen_mode(); // 1 -> 2
    CHECK(eng.state().trip.screen_mode == 2u);
    uint8_t tcb[16], tcf[32];
    const size_t tcbl = encode_trip_clock(TripClockMsg{1200u, 5u, 610u, 85u, 0xFFu}, tcb, sizeof(tcb));
    const size_t tcfl = encode_frames(static_cast<uint8_t>(MsgType::TRIP_CLOCK), 2u, tcb, tcbl, tcf, sizeof(tcf));
    eng.ingest_rx_bytes(tcf, tcfl);
    eng.process_rx(100u);
    CHECK(eng.state().trip.screen_mode == 2u);

    // 7. Phone ends the ride by sending MAN_NONE -> turn card must clear, not keep the last arrow
    for (const uint8_t type : {static_cast<uint8_t>(MAN_RIGHT), static_cast<uint8_t>(MAN_NONE)}) {
        ManeuverMsg man{};
        man.type = type;
        uint8_t mb[64], mf[96];
        const size_t mbl = encode_maneuver(man, mb, sizeof(mb));
        const size_t mfl = encode_frames(static_cast<uint8_t>(MsgType::MANEUVER), 3u, mb, mbl, mf, sizeof(mf));
        CHECK(mfl > 0u && eng.ingest_rx_bytes(mf, mfl) == mfl);
        eng.process_rx(100u);
        CHECK(eng.state().has_maneuver == (type == MAN_RIGHT));
    }

    LaneInfoMsg lm8{};
    lm8.count = 8u;
    lm8.dist_m = 120u;
    for (int i = 0; i < 8; ++i) lm8.lanes[i] = static_cast<uint8_t>(LANE_DIR_STRAIGHT | ((i < 4) ? LANE_FORBID_MOTO : LANE_RECOMMENDED));
    eng.set_lane_info(lm8);
    eng.mutable_state().pose = PoseMsg{100u, 1000, 1000, 50u, 0u, 800u, 0, 5u, FLAG_GPS_OK | FLAG_HAS_ROUTE};
    eng.mutable_state().has_pose = true;
    eng.mutable_state().pose_rx_ms = 1000u;
    eng.tick_and_prepare(1000u);
    const DisplayPose p_ok = eng.last_display_pose();
    eng.tick_and_prepare(6500u); // >5s stale -> gps_lost freezes position instead of extrapolating infinitely
    const DisplayPose p_lost = eng.last_display_pose();
    CHECK(p_lost.gps_lost && p_lost.x_q4 == p_ok.x_q4 && p_lost.y_q4 == p_ok.y_q4);

    uint16_t band[240 * 32];
    uint16_t band_swap[240 * 32];
    for (int y = 0; y < 320; y += 32) {
        eng.render_band(y, 32, band, false);
        eng.render_band(y, 32, band_swap, true);
        for (int i = 0; i < 240 * 32; ++i) CHECK(swap_rgb565(band[i]) == band_swap[i]);
    }

    // 8. LANE_MOTO_ONLY round-trip & street label clears bottom-left speed-limit circle (240x320)
    LaneInfoMsg lm_rt{};
    lm_rt.count = 2u;
    lm_rt.flags = LANE_FLAG_DIVIDER;
    lm_rt.lanes[0] = LANE_DIR_STRAIGHT | LANE_FORBID_MOTO;
    lm_rt.lanes[1] = LANE_DIR_STRAIGHT | LANE_MOTO_ONLY | LANE_RECOMMENDED;
    uint8_t lbuf[16];
    const size_t lblen = encode_lane_info(lm_rt, lbuf, sizeof(lbuf));
    LaneInfoMsg lm_dec{};
    CHECK(decode_lane_info(lbuf, lblen, lm_dec) && (lm_dec.lanes[1] & LANE_MOTO_ONLY) != 0u);

    // Place a tile with a label sitting right inside the speed-limit circle box (30, map_y1 - 30)
    MotoNavEngine eng_lbl;
    eng_lbl.init(HW_PC_SIM, 240, 320, CAP_NONE, 1u);
    auto& st_lbl = eng_lbl.mutable_state();
    st_lbl.hello.cos_lat0_q15 = 32768u;
    st_lbl.has_hello = true;
    const int32_t lx0 = 500 * 512 + 256;
    const int32_t ly0 = 500 * 512 + 256;
    std::vector<uint8_t> tlbl(128);
    ByteWriter twl(tlbl.data(), tlbl.size());
    twl.write_i32(500); twl.write_i32(500); twl.write_u8(1u); twl.write_u8(1u);
    twl.write_u8(pack_tile_poly_hdr(TilePolyHdr{2u, false, false, false, false}));
    twl.write_u8(2u); twl.write_u16(0u); twl.write_u16(256u); twl.write_u8(0x80u); twl.write_i16(512); twl.write_i16(256);
    const char* test_street = "Đường Phạm Văn Đồng";
    twl.write_u16(256u - 110u); // shifts left into speed-limit zone
    twl.write_u16(256u - 10u);
    twl.write_u8(static_cast<uint8_t>(std::strlen(test_street)));
    twl.write_bytes(reinterpret_cast<const uint8_t*>(test_street), std::strlen(test_street));
    CHECK(st_lbl.ingest_tile(tlbl.data(), twl.pos()));
    st_lbl.pose = PoseMsg{100u, lx0, ly0 + 50, 0u, 0u, 1000u, 0, 5u, FLAG_GPS_OK};
    st_lbl.has_pose = true;
    st_lbl.pose_rx_ms = 100u;
    st_lbl.traffic_sign.speed_limit_kmh = 100u;
    st_lbl.has_traffic_sign = true;
    st_lbl.sign_rx_ms = 100u;
    eng_lbl.tick_and_prepare(100u);
    if (eng_lbl.scene().label_count > 0u) {
        const DrawLabel& dl = eng_lbl.scene().labels[0];
        CHECK(dl.x_px - dl.half_w > 54); // must clear speed-limit sign box!
    }
}

void test_rx_recovers_after_lost_write() {
    MotoNavEngine eng;
    eng.init(1u, 240u, 320u, 0u, 1u);
    // A 600-byte message arrives in 182-byte writes and the second write is lost
    std::vector<uint8_t> body(600, 0xAAu), frames(1024);
    frames.resize(encode_frames(static_cast<uint8_t>(MsgType::TILE), 1u, body.data(), body.size(), frames.data(), frames.size()));
    for (size_t o = 0u; o < frames.size(); o += 182u) {
        if (o != 182u) eng.ingest_rx_bytes(frames.data() + o, std::min<size_t>(182u, frames.size() - o));
    }
    eng.process_rx(1000u);
    CHECK(!eng.state().has_pose);

    // The next message, after a quiet gap, must be understood at once
    PoseMsg pose{};
    pose.x = 123;
    uint8_t pose_body[32], pose_frame[64];
    const size_t bl = encode_pose(pose, pose_body, sizeof(pose_body));
    const size_t fl = encode_frames(static_cast<uint8_t>(MsgType::POSE), 2u, pose_body, bl, pose_frame, sizeof(pose_frame));
    eng.ingest_rx_bytes(pose_frame, fl);
    eng.process_rx(1400u);
    CHECK(eng.state().has_pose && eng.state().pose.x == 123);

    // A message split over two loops 100 ms apart is still one message
    pose.x = 456;
    const size_t bl2 = encode_pose(pose, pose_body, sizeof(pose_body));
    const size_t fl2 = encode_frames(static_cast<uint8_t>(MsgType::POSE), 3u, pose_body, bl2, pose_frame, sizeof(pose_frame));
    eng.ingest_rx_bytes(pose_frame, 10u);
    eng.process_rx(2000u);
    eng.ingest_rx_bytes(pose_frame + 10u, fl2 - 10u);
    eng.process_rx(2100u);
    CHECK(eng.state().pose.x == 456);
}

} // namespace

int main(int argc, char** argv) {
    const std::string golden = (argc >= 2) ? argv[1] : "moto_nav/tests/golden_packets.json";
    const std::string out_dir = (argc >= 3) ? argv[2] : "moto_nav/tests/out";

    test_byte_io_and_crc();
    test_fixed_math_and_coords();
    test_golden_packets(golden);
    test_rx_recovers_after_lost_write();
    test_lru_tile_eviction();
    test_vietnamese_fonts();
    test_dead_reckoning_and_can();
    test_display_hud();
    test_band_render_and_png(out_dir);
    test_audit_regressions();

    std::printf("MotoNav C++ Unit Tests: %d checks run, %d failed\n", g_tests_run, g_tests_failed);
    return (g_tests_failed == 0) ? 0 : 1;
}
