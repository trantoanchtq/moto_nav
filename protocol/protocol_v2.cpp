#include "protocol_v2.hpp"
#include "byte_io.hpp"
#include "crc16.hpp"

namespace motonav {

size_t encode_hello(const HelloMsg& m, uint8_t* out, size_t cap) noexcept {
    ByteWriter w(out, cap);
    w.write_u8(m.proto_ver);
    w.write_u8(m.flags);
    w.write_u16(m.cos_lat0_q15);
    w.write_u32(m.phone_monotonic_ms);
    w.write_u32(m.dataset_ver);
    return w.ok() ? w.pos() : 0u;
}

bool decode_hello(const uint8_t* data, size_t len, HelloMsg& out) noexcept {
    if (len != 12u) return false;
    ByteReader r(data, len);
    out.proto_ver = r.read_u8();
    out.flags = r.read_u8();
    out.cos_lat0_q15 = r.read_u16();
    out.phone_monotonic_ms = r.read_u32();
    out.dataset_ver = r.read_u32();
    if (!r.ok() || r.remaining() != 0u) return false;
    if (out.proto_ver != kProtoVersion || out.cos_lat0_q15 == 0u || out.cos_lat0_q15 > 32768u) {
        return false;
    }
    return true;
}

size_t encode_maneuver(const ManeuverMsg& m, uint8_t* out, size_t cap) noexcept {
    const uint8_t nlen = (m.name_len <= 64u) ? m.name_len : 64u;
    ByteWriter w(out, cap);
    w.write_u16(m.route_id);
    w.write_u32(m.s_turn_dm);
    w.write_u8(m.type);
    w.write_u8(m.exit_or_mod);
    w.write_u32(m.s_next_dm);
    w.write_u8(m.next_type);
    w.write_u8(nlen);
    w.write_bytes(reinterpret_cast<const uint8_t*>(m.street), nlen);
    return w.ok() ? w.pos() : 0u;
}

bool decode_maneuver(const uint8_t* data, size_t len, ManeuverMsg& out) noexcept {
    if (len < 14u) return false;
    ByteReader r(data, len);
    out.route_id = r.read_u16();
    out.s_turn_dm = r.read_u32();
    out.type = r.read_u8();
    out.exit_or_mod = r.read_u8();
    out.s_next_dm = r.read_u32();
    out.next_type = r.read_u8();
    out.name_len = r.read_u8();
    if (!r.ok() || out.name_len > 64u || r.remaining() != out.name_len) return false;
    std::memset(out.street, 0, sizeof(out.street));
    if (out.name_len > 0u) {
        r.read_bytes(reinterpret_cast<uint8_t*>(out.street), out.name_len);
    }
    out.street[out.name_len] = '\0';
    return r.ok();
}

size_t encode_pose(const PoseMsg& m, uint8_t* out, size_t cap) noexcept {
    ByteWriter w(out, cap);
    w.write_u16(m.t_ms);
    w.write_i32(m.x);
    w.write_i32(m.y);
    w.write_u32(m.s_dm);
    w.write_u16(m.heading_cdeg);
    w.write_u16(m.speed_cmps);
    w.write_i16(m.yaw_ddps);
    w.write_u8(m.h_acc_m);
    w.write_u8(m.flags);
    return w.ok() ? w.pos() : 0u;
}

bool decode_pose(const uint8_t* data, size_t len, PoseMsg& out) noexcept {
    if (len != 22u) return false;
    ByteReader r(data, len);
    out.t_ms = r.read_u16();
    out.x = r.read_i32();
    out.y = r.read_i32();
    out.s_dm = r.read_u32();
    out.heading_cdeg = r.read_u16();
    out.speed_cmps = r.read_u16();
    out.yaw_ddps = r.read_i16();
    out.h_acc_m = r.read_u8();
    out.flags = r.read_u8();
    return r.ok() && r.remaining() == 0u;
}

size_t encode_trip_clock(const TripClockMsg& m, uint8_t* out, size_t cap) noexcept {
    ByteWriter w(out, cap);
    w.write_u32(m.rem_dist_m);
    w.write_u16(m.eta_min);
    w.write_u16(m.now_min);
    w.write_u8(m.phone_bat);
    w.write_u8(m.screen_mode);
    return w.ok() ? w.pos() : 0u;
}

bool decode_trip_clock(const uint8_t* data, size_t len, TripClockMsg& out) noexcept {
    if (len != 10u) return false;
    ByteReader r(data, len);
    out.rem_dist_m = r.read_u32();
    out.eta_min = r.read_u16();
    out.now_min = r.read_u16();
    out.phone_bat = r.read_u8();
    out.screen_mode = r.read_u8();
    return r.ok() && r.remaining() == 0u;
}

size_t encode_view_cfg(const ViewCfgMsg& m, uint8_t* out, size_t cap) noexcept {
    ByteWriter w(out, cap);
    w.write_u8(m.zoom_mode);
    w.write_u8(m.theme);
    w.write_u8(m.brightness);
    w.write_u8(m.rotation);
    return w.ok() ? w.pos() : 0u;
}

bool decode_view_cfg(const uint8_t* data, size_t len, ViewCfgMsg& out) noexcept {
    if (len != 4u) return false;
    ByteReader r(data, len);
    out.zoom_mode = r.read_u8();
    out.theme = r.read_u8();
    out.brightness = r.read_u8();
    out.rotation = r.read_u8();
    return r.ok() && r.remaining() == 0u;
}

size_t encode_lane_info(const LaneInfoMsg& m, uint8_t* out, size_t cap) noexcept {
    if (m.count > 8u) return 0u;
    ByteWriter w(out, cap);
    w.write_u8(m.count);
    w.write_u8(m.flags);
    w.write_u16(m.dist_m);
    for (uint8_t i = 0u; i < m.count; ++i) {
        w.write_u8(m.lanes[i]);
    }
    return w.ok() ? w.pos() : 0u;
}

bool decode_lane_info(const uint8_t* data, size_t len, LaneInfoMsg& out) noexcept {
    if (len < 4u) return false;
    ByteReader r(data, len);
    out.count = r.read_u8();
    out.flags = r.read_u8();
    out.dist_m = r.read_u16();
    if (!r.ok() || out.count > 8u || r.remaining() != out.count) return false;
    std::memset(out.lanes, 0, sizeof(out.lanes));
    for (uint8_t i = 0u; i < out.count; ++i) {
        out.lanes[i] = r.read_u8();
    }
    return r.ok();
}

size_t encode_traffic_sign(const TrafficSignMsg& m, uint8_t* out, size_t cap) noexcept {
    if (m.alert_count > 3u) return 0u;
    ByteWriter w(out, cap);
    w.write_u8(m.speed_limit_kmh);
    w.write_u8(m.limit_flags);
    w.write_u8(m.alert_count);
    for (uint8_t i = 0u; i < m.alert_count; ++i) {
        const TrafficSignAlert& a = m.alerts[i];
        if (a.sign_type == 0u || a.sign_type > SIGN_HAZARD_BUMP) return 0u;
        w.write_u8(a.sign_type);
        w.write_u8(a.value);
        w.write_u16(a.dist_m);
        w.write_u32(a.s_alert_dm);
    }
    return w.ok() ? w.pos() : 0u;
}

bool decode_traffic_sign(const uint8_t* data, size_t len, TrafficSignMsg& out) noexcept {
    if (len < 3u) return false;
    ByteReader r(data, len);
    out.speed_limit_kmh = r.read_u8();
    out.limit_flags = r.read_u8();
    out.alert_count = r.read_u8();
    if (!r.ok() || out.alert_count > 3u || r.remaining() != static_cast<size_t>(out.alert_count) * 8u) {
        return false;
    }
    for (uint8_t i = 0u; i < 3u; ++i) {
        out.alerts[i] = TrafficSignAlert{};
    }
    for (uint8_t i = 0u; i < out.alert_count; ++i) {
        TrafficSignAlert& a = out.alerts[i];
        a.sign_type = r.read_u8();
        a.value = r.read_u8();
        a.dist_m = r.read_u16();
        a.s_alert_dm = r.read_u32();
        if (!r.ok() || a.sign_type == 0u || a.sign_type > SIGN_HAZARD_BUMP) return false;
    }
    return r.ok() && r.remaining() == 0u;
}

size_t encode_status(const StatusMsg& m, uint8_t* out, size_t cap) noexcept {
    ByteWriter w(out, cap);
    w.write_u8(m.proto_ver);
    w.write_u8(m.hw);
    w.write_u16(m.w);
    w.write_u16(m.h);
    w.write_u16(m.caps);
    w.write_u8(m.tile_slots);
    w.write_u16(m.tile_slot_bytes);
    w.write_u16(m.route_cap);
    w.write_u32(m.cache_epoch);
    return w.ok() ? w.pos() : 0u;
}

bool decode_status(const uint8_t* data, size_t len, StatusMsg& out) noexcept {
    if (len != 17u) return false;
    ByteReader r(data, len);
    out.proto_ver = r.read_u8();
    out.hw = r.read_u8();
    out.w = r.read_u16();
    out.h = r.read_u16();
    out.caps = r.read_u16();
    out.tile_slots = r.read_u8();
    out.tile_slot_bytes = r.read_u16();
    out.route_cap = r.read_u16();
    out.cache_epoch = r.read_u32();
    return r.ok() && r.remaining() == 0u;
}

size_t encode_ack(const AckMsg& m, uint8_t* out, size_t cap) noexcept {
    ByteWriter w(out, cap);
    w.write_u8(m.type);
    w.write_u8(m.seq);
    w.write_u8(m.status);
    return w.ok() ? w.pos() : 0u;
}

bool decode_ack(const uint8_t* data, size_t len, AckMsg& out) noexcept {
    if (len != 3u) return false;
    ByteReader r(data, len);
    out.type = r.read_u8();
    out.seq = r.read_u8();
    out.status = r.read_u8();
    return r.ok() && r.remaining() == 0u;
}

size_t encode_telemetry(const TelemetryMsg& m, uint8_t* out, size_t cap) noexcept {
    ByteWriter w(out, cap);
    w.write_u16(m.t_ms);
    w.write_u16(m.can_speed_cmps);
    w.write_u8(m.soc_pct);
    w.write_u8(m.mode);
    w.write_u8(m.flags);
    return w.ok() ? w.pos() : 0u;
}

bool decode_telemetry(const uint8_t* data, size_t len, TelemetryMsg& out) noexcept {
    if (len != 7u) return false;
    ByteReader r(data, len);
    out.t_ms = r.read_u16();
    out.can_speed_cmps = r.read_u16();
    out.soc_pct = r.read_u8();
    out.mode = r.read_u8();
    out.flags = r.read_u8();
    return r.ok() && r.remaining() == 0u;
}

size_t encode_route_chunk(uint16_t route_id, uint32_t s0_dm, const PointI32* pts, uint16_t count,
                          uint8_t* out, size_t cap) noexcept {
    if (count == 0u || pts == nullptr) return 0u;
    ByteWriter w(out, cap);
    const int32_t x0 = pts[0].x;
    const int32_t y0 = pts[0].y;
    w.write_u16(route_id);
    w.write_u32(s0_dm);
    w.write_i32(x0);
    w.write_i32(y0);
    w.write_u16(count);

    int32_t px = x0;
    int32_t py = y0;
    for (uint16_t i = 1u; i < count; ++i) {
        const int32_t dx = pts[i].x - px;
        const int32_t dy = pts[i].y - py;
        if (dx >= -127 && dx <= 127 && dy >= -127 && dy <= 127) {
            w.write_i8(static_cast<int8_t>(dx));
            w.write_i8(static_cast<int8_t>(dy));
        } else {
            const int32_t rx = pts[i].x - x0;
            const int32_t ry = pts[i].y - y0;
            if (rx < -32768 || rx > 32767 || ry < -32768 || ry > 32767) {
                return 0u;
            }
            w.write_u8(0x80u);
            w.write_i16(static_cast<int16_t>(rx));
            w.write_i16(static_cast<int16_t>(ry));
        }
        px = pts[i].x;
        py = pts[i].y;
    }
    return w.ok() ? w.pos() : 0u;
}

bool decode_route_chunk(const uint8_t* data, size_t len, uint16_t& route_id, uint32_t& s0_dm,
                        PointI32* pts_out, uint16_t max_pts, uint16_t& count_out) noexcept {
    if (!data || len < 16u) return false;
    ByteReader r(data, len);
    route_id = r.read_u16();
    s0_dm = r.read_u32();
    const int32_t x0 = r.read_i32();
    const int32_t y0 = r.read_i32();
    const uint16_t count = r.read_u16();
    if (!r.ok() || count == 0u || count > max_pts) return false;

    static constexpr int64_t kMaxWorldUnits = 60000000LL; // > Earth Mercator bounds (0.5m units)
    int64_t cx = x0;
    int64_t cy = y0;
    if (cx < -kMaxWorldUnits || cx > kMaxWorldUnits || cy < -kMaxWorldUnits || cy > kMaxWorldUnits) return false;
    if (pts_out) {
        pts_out[0].x = x0;
        pts_out[0].y = y0;
    }

    for (uint16_t i = 1u; i < count; ++i) {
        const uint8_t first = r.read_u8();
        if (!r.ok()) return false;
        if (first == 0x80u) {
            const int16_t rx = r.read_i16();
            const int16_t ry = r.read_i16();
            if (!r.ok()) return false;
            cx = static_cast<int64_t>(x0) + static_cast<int64_t>(rx);
            cy = static_cast<int64_t>(y0) + static_cast<int64_t>(ry);
        } else {
            const int8_t dx = static_cast<int8_t>(first);
            const int8_t dy = r.read_i8();
            if (!r.ok()) return false;
            cx += static_cast<int64_t>(dx);
            cy += static_cast<int64_t>(dy);
        }
        if (cx < -kMaxWorldUnits || cx > kMaxWorldUnits || cy < -kMaxWorldUnits || cy > kMaxWorldUnits) return false;
        if (pts_out) {
            pts_out[i].x = static_cast<int32_t>(cx);
            pts_out[i].y = static_cast<int32_t>(cy);
        }
    }

    if (r.remaining() != 0u) return false;
    count_out = count;
    return true;
}

size_t encode_frames(uint8_t type, uint8_t seq, const uint8_t* body, size_t body_len,
                     uint8_t* out_buf, size_t out_cap, size_t max_frag_payload) noexcept {
    if (max_frag_payload == 0u || max_frag_payload > kMaxFragPayload) return 0u;
    if (body == nullptr && body_len > 0u) return 0u;

    const bool force_crc = (type == static_cast<uint8_t>(MsgType::ROUTE_CHUNK)) ||
                           (type == static_cast<uint8_t>(MsgType::TILE));
    size_t total_len = body_len + (force_crc ? 2u : 0u);
    size_t frag_total = (total_len == 0u) ? 1u : ((total_len + max_frag_payload - 1u) / max_frag_payload);
    if (!force_crc && frag_total > 1u) {
        total_len = body_len + 2u;
        frag_total = (total_len + max_frag_payload - 1u) / max_frag_payload;
    }
    if (frag_total > kMaxFrags || total_len > kMaxMsgBytes) return 0u;

    const bool has_crc = (total_len != body_len);
    const uint16_t crc = has_crc ? crc16_ccitt(body, body_len) : 0u;
    const uint8_t crc_bytes[2] = {
        static_cast<uint8_t>(crc & 0xFFu),
        static_cast<uint8_t>((crc >> 8) & 0xFFu)
    };

    ByteWriter w(out_buf, out_cap);
    size_t offset = 0u;
    for (size_t idx = 0u; idx < frag_total; ++idx) {
        const size_t chunk_len = (total_len - offset > max_frag_payload) ? max_frag_payload : (total_len - offset);
        w.write_u8(type);
        w.write_u8(seq);
        w.write_u8(static_cast<uint8_t>(((idx & 0x0Fu) << 4) | ((frag_total - 1u) & 0x0Fu)));
        w.write_u8(static_cast<uint8_t>(chunk_len));
        for (size_t k = 0u; k < chunk_len; ++k) {
            const size_t pos = offset + k;
            const uint8_t b = (pos < body_len) ? body[pos] : crc_bytes[pos - body_len];
            w.write_u8(b);
        }
        offset += chunk_len;
    }
    return w.ok() ? w.pos() : 0u;
}

void FrameStreamParser::emit_error(uint8_t type, uint8_t seq, uint8_t status,
                                   MessageCallback cb, void* ctx) noexcept {
    if (cb) {
        ParsedMessage msg{};
        msg.type = type;
        msg.seq = seq;
        msg.frag_total = 1u;
        msg.body = nullptr;
        msg.body_len = 0u;
        msg.status = status;
        cb(msg, ctx);
    }
}

void FrameStreamParser::handle_complete_fragment(MessageCallback cb, void* ctx) noexcept {
    const uint8_t type = hdr_[0];
    const uint8_t seq = hdr_[1];
    const uint8_t frag_byte = hdr_[2];
    const uint8_t frag_len = hdr_[3];

    const uint8_t frag_idx = static_cast<uint8_t>((frag_byte >> 4) & 0x0Fu);
    const uint8_t frag_total = static_cast<uint8_t>((frag_byte & 0x0Fu) + 1u);

    if (frag_idx >= frag_total || frag_total > kMaxFrags) {
        asm_active_ = false;
        emit_error(type, seq, ACK_BAD, cb, ctx);
        return;
    }

    if (frag_idx == 0u) {
        asm_active_ = true;
        asm_type_ = type;
        asm_seq_ = seq;
        asm_total_ = frag_total;
        asm_next_idx_ = 0u;
        asm_len_ = 0u;
    } else if (!asm_active_ || type != asm_type_ || seq != asm_seq_ ||
               frag_total != asm_total_ || frag_idx != asm_next_idx_) {
        asm_active_ = false;
        emit_error(type, seq, ACK_BAD, cb, ctx);
        return;
    }

    if (asm_len_ + frag_len > kMaxMsgBytes) {
        asm_active_ = false;
        emit_error(type, seq, ACK_NO_MEM, cb, ctx);
        return;
    }

    if (frag_len > 0u) {
        std::memcpy(asm_buf_ + asm_len_, frag_buf_, frag_len);
        asm_len_ += frag_len;
    }
    ++asm_next_idx_;

    if (asm_next_idx_ == asm_total_) {
        asm_active_ = false;
        size_t body_len = asm_len_;
        uint8_t status = ACK_OK;
        if (requires_crc16(asm_type_, asm_total_)) {
            if (asm_len_ < 2u) {
                status = ACK_BAD;
                body_len = 0u;
            } else {
                body_len = asm_len_ - 2u;
                const uint16_t rx_crc = static_cast<uint16_t>(asm_buf_[body_len]) |
                                        (static_cast<uint16_t>(asm_buf_[body_len + 1u]) << 8);
                const uint16_t calc_crc = crc16_ccitt(asm_buf_, body_len);
                if (rx_crc != calc_crc) {
                    status = ACK_CRC_ERR;
                }
            }
        }
        if (cb) {
            ParsedMessage msg{};
            msg.type = asm_type_;
            msg.seq = asm_seq_;
            msg.frag_total = asm_total_;
            msg.body = (status == ACK_OK) ? asm_buf_ : nullptr;
            msg.body_len = (status == ACK_OK) ? body_len : 0u;
            msg.status = status;
            cb(msg, ctx);
        }
    }
}

void FrameStreamParser::feed(const uint8_t* data, size_t len, MessageCallback cb, void* ctx) noexcept {
    if (data == nullptr || len == 0u) return;

    size_t i = 0u;
    while (i < len) {
        if (state_ == State::READ_HDR) {
            hdr_[hdr_pos_++] = data[i++];
            if (hdr_pos_ == kFrameHdrSize) {
                const uint8_t frag_len = hdr_[3];
                if (frag_len > kMaxFragPayload) {
                    const uint8_t bad_type = hdr_[0];
                    const uint8_t bad_seq = hdr_[1];
                    hdr_pos_ = 0u;
                    asm_active_ = false;
                    emit_error(bad_type, bad_seq, ACK_BAD, cb, ctx);
                    continue;
                }
                if (frag_len == 0u) {
                    hdr_pos_ = 0u;
                    handle_complete_fragment(cb, ctx);
                } else {
                    frag_pos_ = 0u;
                    state_ = State::READ_FRAG;
                }
            }
        } else {
            const uint8_t frag_len = hdr_[3];
            const size_t need = static_cast<size_t>(frag_len) - frag_pos_;
            const size_t avail = len - i;
            const size_t take = (avail < need) ? avail : need;
            std::memcpy(frag_buf_ + frag_pos_, data + i, take);
            frag_pos_ = static_cast<uint8_t>(frag_pos_ + take);
            i += take;
            if (frag_pos_ == frag_len) {
                hdr_pos_ = 0u;
                state_ = State::READ_HDR;
                handle_complete_fragment(cb, ctx);
            }
        }
    }
}

} // namespace motonav
