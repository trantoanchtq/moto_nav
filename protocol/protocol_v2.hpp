#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace motonav {

static constexpr uint8_t kProtoVersion = 2u;

// Frame header: [type:u8][seq:u8][frag:u8][len:u8]
static constexpr size_t kFrameHdrSize = 4u;
static constexpr size_t kMaxFragPayload = 240u;
static constexpr size_t kMaxFrags = 16u;
static constexpr size_t kMaxMsgBytes = kMaxFragPayload * kMaxFrags; // 3840 B
static constexpr size_t kMaxTileBodyBytes = 3838u; // 3840 - 2 B CRC16

enum class MsgType : uint8_t {
    HELLO       = 0x00,
    MANEUVER    = 0x01,
    POSE        = 0x02,
    ROUTE_CHUNK = 0x03,
    TILE        = 0x04,
    TRIP_CLOCK   = 0x05,
    VIEW_CFG     = 0x06,
    TRAFFIC_SIGN = 0x07,
    LANE_INFO    = 0x08,

    STATUS       = 0x81,
    ACK         = 0x82,
    TELEMETRY   = 0x83,
};

enum PoseFlags : uint8_t {
    FLAG_GPS_OK    = 0x01,
    FLAG_SNAPPED   = 0x02,
    FLAG_OFF_ROUTE = 0x04,
    FLAG_TUNNEL    = 0x08,
    FLAG_HAS_ROUTE = 0x10,
    FLAG_STOPPED   = 0x20,
};

enum AckStatus : uint8_t {
    ACK_OK      = 0u,
    ACK_CRC_ERR = 1u,
    ACK_NO_MEM  = 2u,
    ACK_BAD     = 3u,
};

enum HwKind : uint8_t {
    HW_ESP32_C3 = 1u,
    HW_ESP32_S3 = 2u,
    HW_PC_SIM   = 3u,
};

enum StatusCaps : uint16_t {
    CAP_NONE   = 0x0000u,
    CAP_CAN    = 0x0001u,
    CAP_PSRAM  = 0x0002u,
    CAP_AMOLED = 0x0004u,
};

enum ManeuverType : uint8_t {
    MAN_NONE            = 0u,
    MAN_DEPART          = 1u,
    MAN_STRAIGHT        = 2u,
    MAN_SLIGHT_LEFT     = 3u,
    MAN_LEFT            = 4u,
    MAN_SHARP_LEFT      = 5u,
    MAN_SLIGHT_RIGHT    = 6u,
    MAN_RIGHT           = 7u,
    MAN_SHARP_RIGHT     = 8u,
    MAN_UTURN_LEFT      = 9u,
    MAN_UTURN_RIGHT     = 10u,
    MAN_ROUNDABOUT      = 11u,
    MAN_ALLEY_LEFT      = 12u,
    MAN_ALLEY_RIGHT     = 13u,
    MAN_ARRIVE          = 14u,
};

// Exact floor division by 512 (matches arithmetic right shift X >> 9 for negative ints, INT32_MIN-safe)
inline int32_t floor_div_512(int32_t v) noexcept {
    const int64_t vv = static_cast<int64_t>(v);
    return (vv >= 0) ? static_cast<int32_t>(vv >> 9) : static_cast<int32_t>(-(((-vv) + 511) >> 9));
}

inline int32_t tile_local_coord(int32_t v, int32_t t) noexcept {
    return v - (t * 512);
}

inline bool requires_crc16(uint8_t type, uint8_t frag_total) noexcept {
    return (type == static_cast<uint8_t>(MsgType::ROUTE_CHUNK)) ||
           (type == static_cast<uint8_t>(MsgType::TILE)) ||
           (frag_total > 1u);
}

struct HelloMsg {
    uint8_t proto_ver = kProtoVersion;
    uint8_t flags = 0u;
    uint16_t cos_lat0_q15 = 32189u; // ~cos(10.8 deg) * 32768
    uint32_t phone_monotonic_ms = 0u;
    uint32_t dataset_ver = 0u;
};

struct ManeuverMsg {
    uint16_t route_id = 0u;
    uint32_t s_turn_dm = 0u;
    uint8_t type = 0u;
    uint8_t exit_or_mod = 0u;
    uint32_t s_next_dm = 0u;
    uint8_t next_type = 0u;
    uint8_t name_len = 0u;
    char street[65] = {};
};

struct PoseMsg {
    uint16_t t_ms = 0u;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t s_dm = 0xFFFFFFFFu;
    uint16_t heading_cdeg = 65535u;
    uint16_t speed_cmps = 0u;
    int16_t yaw_ddps = 0;
    uint8_t h_acc_m = 255u;
    uint8_t flags = 0u;
};

struct TripClockMsg {
    uint32_t rem_dist_m = 0u;
    uint16_t eta_min = 65535u;
    uint16_t now_min = 65535u;
    uint8_t phone_bat = 255u;
    uint8_t screen_mode = 0u; // 0=clock/wait, 1=map, 2=big arrow, 3=arrived
};

struct ViewCfgMsg {
    uint8_t zoom_mode = 0u;  // 0=auto, 1=close(115m), 2=med(160m), 3=wide(220m)
    uint8_t theme = 0u;      // 0=night, 1=sunlight
    uint8_t brightness = 80u;
    uint8_t rotation = 0u;
};

enum LaneEntryBits : uint8_t {
    LANE_DIR_STRAIGHT = 0x01u,
    LANE_DIR_LEFT     = 0x02u,
    LANE_DIR_RIGHT    = 0x04u,
    LANE_DIR_UTURN    = 0x08u,
    LANE_FORBID_MOTO  = 0x10u,
    LANE_RECOMMENDED  = 0x20u,
    LANE_BUS_BRT      = 0x40u,
    LANE_MOTO_ONLY    = 0x80u,
};

enum LaneInfoFlags : uint8_t {
    LANE_FLAG_DIVIDER   = 0x01u, // hard divider between forbidden inner lanes and motorcycle lanes
    LANE_FLAG_TIME_COND = 0x02u, // time-conditional restriction active
    LANE_FLAG_UPCOMING  = 0x04u, // approaching lane-restricted segment
};

struct LaneInfoMsg {
    uint8_t count = 0u;      // 0 = clear/hide, 1..8 = lanes ordered LEFT -> RIGHT
    uint8_t flags = 0u;
    uint16_t dist_m = 0u;    // 0 = currently inside segment, >0 = meters ahead
    uint8_t lanes[8] = {};
};

enum SignLimitFlags : uint8_t {
    SIGN_LIMIT_RESIDENTIAL = 0x01u,
    SIGN_LIMIT_VERIFIED    = 0x02u,
    SIGN_LIMIT_OVERSPEED   = 0x04u,
};

enum SignType : uint8_t {
    SIGN_NONE          = 0u,
    SIGN_CAM_RED_LIGHT = 1u,
    SIGN_CAM_SPEED     = 2u,
    SIGN_ENTER_KDC     = 3u,
    SIGN_EXIT_KDC      = 4u,
    SIGN_RAILWAY       = 5u,
    SIGN_NO_MOTO_AHEAD = 6u,
    SIGN_HAZARD_BUMP   = 7u,
};

struct TrafficSignAlert {
    uint8_t sign_type = 0u;
    uint8_t value = 0u;
    uint16_t dist_m = 0u;
    uint32_t s_alert_dm = 0xFFFFFFFFu;
};

struct TrafficSignMsg {
    uint8_t speed_limit_kmh = 0u; // 0 = no data -> hide speed sign
    uint8_t limit_flags = 0u;
    uint8_t alert_count = 0u;     // 0..3
    TrafficSignAlert alerts[3] = {};
};

struct StatusMsg {
    uint8_t proto_ver = kProtoVersion;
    uint8_t hw = HW_PC_SIM;
    uint16_t w = 240u;
    uint16_t h = 320u;
    uint16_t caps = CAP_NONE;
    uint8_t tile_slots = 9u;
    uint16_t tile_slot_bytes = 4096u;
    uint16_t route_cap = 768u;
    uint32_t cache_epoch = 1u;
};

struct AckMsg {
    uint8_t type = 0u;
    uint8_t seq = 0u;
    uint8_t status = ACK_OK;
};

struct TelemetryMsg {
    uint16_t t_ms = 0u;
    uint16_t can_speed_cmps = 0u;
    uint8_t soc_pct = 255u;
    uint8_t mode = 0u;
    uint8_t flags = 0u;
};

struct PointI32 {
    int32_t x;
    int32_t y;
};

struct PointU16 {
    uint16_t x;
    uint16_t y;
};

struct TilePolyHdr {
    uint8_t road_class; // 0..3
    bool oneway;
    bool bridge;
    bool tunnel;
    bool no_moto;
};

inline uint8_t pack_tile_poly_hdr(const TilePolyHdr& h) noexcept {
    return static_cast<uint8_t>(
        (h.road_class & 0x03u) |
        (h.oneway ? 0x04u : 0u) |
        (h.bridge ? 0x08u : 0u) |
        (h.tunnel ? 0x10u : 0u) |
        (h.no_moto ? 0x20u : 0u)
    );
}

inline TilePolyHdr unpack_tile_poly_hdr(uint8_t b) noexcept {
    TilePolyHdr h{};
    h.road_class = b & 0x03u;
    h.oneway = (b & 0x04u) != 0u;
    h.bridge = (b & 0x08u) != 0u;
    h.tunnel = (b & 0x10u) != 0u;
    h.no_moto = (b & 0x20u) != 0u;
    return h;
}

// Payload encoders / decoders (payload without 4B frame header; ROUTE_CHUNK/TILE without trailing CRC16)
size_t encode_hello(const HelloMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_hello(const uint8_t* data, size_t len, HelloMsg& out) noexcept;

size_t encode_maneuver(const ManeuverMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_maneuver(const uint8_t* data, size_t len, ManeuverMsg& out) noexcept;

size_t encode_pose(const PoseMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_pose(const uint8_t* data, size_t len, PoseMsg& out) noexcept;

size_t encode_trip_clock(const TripClockMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_trip_clock(const uint8_t* data, size_t len, TripClockMsg& out) noexcept;

size_t encode_view_cfg(const ViewCfgMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_view_cfg(const uint8_t* data, size_t len, ViewCfgMsg& out) noexcept;

size_t encode_lane_info(const LaneInfoMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_lane_info(const uint8_t* data, size_t len, LaneInfoMsg& out) noexcept;

size_t encode_traffic_sign(const TrafficSignMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_traffic_sign(const uint8_t* data, size_t len, TrafficSignMsg& out) noexcept;

size_t encode_status(const StatusMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_status(const uint8_t* data, size_t len, StatusMsg& out) noexcept;

size_t encode_ack(const AckMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_ack(const uint8_t* data, size_t len, AckMsg& out) noexcept;

size_t encode_telemetry(const TelemetryMsg& m, uint8_t* out, size_t cap) noexcept;
bool   decode_telemetry(const uint8_t* data, size_t len, TelemetryMsg& out) noexcept;

// Encode ROUTE_CHUNK body (without trailing CRC16; frame encoder appends CRC16)
size_t encode_route_chunk(uint16_t route_id, uint32_t s0_dm, const PointI32* pts, uint16_t count,
                          uint8_t* out, size_t cap) noexcept;

// Decode ROUTE_CHUNK body (payload without trailing CRC16)
bool decode_route_chunk(const uint8_t* data, size_t len, uint16_t& route_id, uint32_t& s0_dm,
                        PointI32* pts_out, uint16_t max_pts, uint16_t& count_out) noexcept;

// Frame encoder: appends CRC16 if requires_crc16(type, frag_total) and splits into 4B-header frames.
// Returns total bytes written into out_buf, or 0 on overflow/invalid args.
size_t encode_frames(uint8_t type, uint8_t seq, const uint8_t* body, size_t body_len,
                     uint8_t* out_buf, size_t out_cap,
                     size_t max_frag_payload = kMaxFragPayload) noexcept;

struct ParsedMessage {
    uint8_t type = 0u;
    uint8_t seq = 0u;
    uint8_t frag_total = 1u;
    const uint8_t* body = nullptr; // stripped of trailing CRC16 if present
    size_t body_len = 0u;
    uint8_t status = ACK_OK;
};

// Incremental byte-stream parser (works identically over TCP LAN, BLE chunks, or SPSC ring).
// Keeps static staging buffer of 3840 B so zero heap allocation occurs.
class FrameStreamParser {
public:
    typedef void (*MessageCallback)(const ParsedMessage& msg, void* ctx);

    FrameStreamParser() noexcept { reset(); }

    void reset() noexcept {
        state_ = State::READ_HDR;
        hdr_pos_ = 0u;
        frag_pos_ = 0u;
        asm_active_ = false;
        asm_type_ = 0u;
        asm_seq_ = 0u;
        asm_total_ = 0u;
        asm_next_idx_ = 0u;
        asm_len_ = 0u;
    }

    void feed(const uint8_t* data, size_t len, MessageCallback cb, void* ctx) noexcept;

private:
    enum class State : uint8_t { READ_HDR, READ_FRAG };

    void handle_complete_fragment(MessageCallback cb, void* ctx) noexcept;
    void emit_error(uint8_t type, uint8_t seq, uint8_t status, MessageCallback cb, void* ctx) noexcept;

    State state_ = State::READ_HDR;
    uint8_t hdr_[kFrameHdrSize] = {};
    uint8_t hdr_pos_ = 0u;
    uint8_t frag_buf_[kMaxFragPayload] = {};
    uint8_t frag_pos_ = 0u;

    bool asm_active_ = false;
    uint8_t asm_type_ = 0u;
    uint8_t asm_seq_ = 0u;
    uint8_t asm_total_ = 0u;
    uint8_t asm_next_idx_ = 0u;
    uint8_t asm_buf_[kMaxMsgBytes] = {};
    size_t asm_len_ = 0u;
};

} // namespace motonav
