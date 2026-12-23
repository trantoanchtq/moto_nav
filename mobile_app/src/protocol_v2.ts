/**
 * MotoNav Protocol v2.1 wire encoder/decoder & EPSG:3857 0.5 m projection.
 * Wire-identical to moto_nav/protocol/protocol_v2.{hpp,cpp} and moto_nav/tools/protocol_v2.py.
 * Node v22 native strip-types compatible (no TS enum / parameter properties).
 */

export const PROTO_VERSION = 2;
export const FRAME_HDR_SIZE = 4;
export const MAX_FRAG_PAYLOAD = 240;
export const MAX_FRAGS = 16;
export const MAX_MSG_BYTES = MAX_FRAG_PAYLOAD * MAX_FRAGS; // 3840
export const MAX_TILE_BODY_BYTES = 3838;

export const MSG_HELLO = 0x00;
export const MSG_MANEUVER = 0x01;
export const MSG_POSE = 0x02;
export const MSG_ROUTE_CHUNK = 0x03;
export const MSG_TILE = 0x04;
export const MSG_TRIP_CLOCK = 0x05;
export const MSG_VIEW_CFG = 0x06;
export const MSG_TRAFFIC_SIGN = 0x07;
export const MSG_LANE_INFO = 0x08;

export const MSG_STATUS = 0x81;
export const MSG_ACK = 0x82;
export const MSG_TELEMETRY = 0x83;

export const FLAG_GPS_OK = 0x01;
export const FLAG_SNAPPED = 0x02;
export const FLAG_OFF_ROUTE = 0x04;
export const FLAG_TUNNEL = 0x08;
export const FLAG_HAS_ROUTE = 0x10;
export const FLAG_STOPPED = 0x20;

export const LANE_DIR_STRAIGHT = 0x01;
export const LANE_DIR_LEFT = 0x02;
export const LANE_DIR_RIGHT = 0x04;
export const LANE_DIR_UTURN = 0x08;
export const LANE_FORBID_MOTO = 0x10;
export const LANE_RECOMMENDED = 0x20;
export const LANE_BUS_BRT = 0x40;
export const LANE_MOTO_ONLY = 0x80;

export const LANE_FLAG_DIVIDER = 0x01;
export const LANE_FLAG_TIME_COND = 0x02;
export const LANE_FLAG_UPCOMING = 0x04;

export const SIGN_LIMIT_RESIDENTIAL = 0x01;
export const SIGN_LIMIT_VERIFIED = 0x02;
export const SIGN_LIMIT_OVERSPEED = 0x04;

export const SIGN_CAM_RED_LIGHT = 1;
export const SIGN_CAM_SPEED = 2;
export const SIGN_ENTER_KDC = 3;
export const SIGN_EXIT_KDC = 4;
export const SIGN_RAILWAY = 5;
export const SIGN_NO_MOTO_AHEAD = 6;
export const SIGN_HAZARD_BUMP = 7;

export const ACK_OK = 0;
export const ACK_CRC_ERR = 1;
export const ACK_NO_MEM = 2;
export const ACK_BAD = 3;

export const MAN_NONE = 0;
export const MAN_DEPART = 1;
export const MAN_STRAIGHT = 2;
export const MAN_SLIGHT_LEFT = 3;
export const MAN_LEFT = 4;
export const MAN_SHARP_LEFT = 5;
export const MAN_SLIGHT_RIGHT = 6;
export const MAN_RIGHT = 7;
export const MAN_SHARP_RIGHT = 8;
export const MAN_UTURN_LEFT = 9;
export const MAN_UTURN_RIGHT = 10;
export const MAN_ROUNDABOUT = 11;
export const MAN_ALLEY_LEFT = 12;
export const MAN_ALLEY_RIGHT = 13;
export const MAN_ARRIVE = 14;

export const EARTH_RADIUS_M = 6378137.0;
export const MAX_MERCATOR_LAT = 85.05112878;

function utf8Encode(str: string): Uint8Array {
  const out: number[] = [];
  for (let i = 0; i < str.length; i++) {
    let cp = str.charCodeAt(i);
    if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < str.length) {
      const lo = str.charCodeAt(i + 1);
      if (lo >= 0xdc00 && lo <= 0xdfff) {
        cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
        i++;
      }
    }
    if (cp < 0x80) {
      out.push(cp);
    } else if (cp < 0x800) {
      out.push(0xc0 | (cp >> 6), 0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
      out.push(0xe0 | (cp >> 12), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
    } else {
      out.push(0xf0 | (cp >> 18), 0x80 | ((cp >> 12) & 0x3f), 0x80 | ((cp >> 6) & 0x3f), 0x80 | (cp & 0x3f));
    }
  }
  return new Uint8Array(out);
}

function utf8DecodeStrict(bytes: Uint8Array): string {
  let out = '';
  let i = 0;
  while (i < bytes.length) {
    const b0 = bytes[i++];
    let cp = 0;
    if (b0 < 0x80) {
      cp = b0;
    } else if ((b0 & 0xe0) === 0xc0) {
      if (i >= bytes.length) throw new RangeError('Truncated UTF-8 2-byte sequence');
      const b1 = bytes[i++];
      if ((b1 & 0xc0) !== 0x80) throw new RangeError('Invalid UTF-8 continuation');
      cp = ((b0 & 0x1f) << 6) | (b1 & 0x3f);
      if (cp < 0x80) throw new RangeError('Overlong UTF-8 2-byte sequence');
    } else if ((b0 & 0xf0) === 0xe0) {
      if (i + 1 >= bytes.length) throw new RangeError('Truncated UTF-8 3-byte sequence');
      const b1 = bytes[i++];
      const b2 = bytes[i++];
      if ((b1 & 0xc0) !== 0x80 || (b2 & 0xc0) !== 0x80) throw new RangeError('Invalid UTF-8 continuation');
      cp = ((b0 & 0x0f) << 12) | ((b1 & 0x3f) << 6) | (b2 & 0x3f);
      if (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff)) throw new RangeError('Invalid UTF-8 3-byte codepoint');
    } else if ((b0 & 0xf8) === 0xf0) {
      if (i + 2 >= bytes.length) throw new RangeError('Truncated UTF-8 4-byte sequence');
      const b1 = bytes[i++];
      const b2 = bytes[i++];
      const b3 = bytes[i++];
      if ((b1 & 0xc0) !== 0x80 || (b2 & 0xc0) !== 0x80 || (b3 & 0xc0) !== 0x80) {
        throw new RangeError('Invalid UTF-8 continuation');
      }
      cp = ((b0 & 0x07) << 18) | ((b1 & 0x3f) << 12) | ((b2 & 0x3f) << 6) | (b3 & 0x3f);
      if (cp < 0x10000 || cp > 0x10ffff) throw new RangeError('Out-of-range UTF-8 4-byte codepoint');
    } else {
      throw new RangeError('Invalid UTF-8 lead byte');
    }
    if (cp <= 0xffff) {
      out += String.fromCharCode(cp);
    } else {
      const u = cp - 0x10000;
      out += String.fromCharCode(0xd800 + (u >> 10), 0xdc00 + (u & 0x3ff));
    }
  }
  return out;
}

export interface HelloMsg {
  protoVer: number;
  flags: number;
  cosLat0Q15: number;
  phoneMonotonicMs: number;
  datasetVer: number;
}

export interface ManeuverMsg {
  routeId: number;
  sTurnDm: number;
  type: number;
  exitOrMod: number;
  sNextDm: number;
  nextType: number;
  street: string;
}

export interface PoseMsg {
  tMs: number;
  x: number;
  y: number;
  sDm: number;
  headingCdeg: number;
  speedCmps: number;
  yawDdps: number;
  hAccM: number;
  flags: number;
}

export interface RouteChunkMsg {
  routeId: number;
  s0Dm: number;
  pts: Array<[number, number]>;
}

export interface TilePolyline {
  roadClass: number; // 0..3
  oneway: boolean;
  bridge: boolean;
  tunnel: boolean;
  noMoto: boolean;
  pts: Array<[number, number]>; // 0..512 inclusive
}

export interface TileLabel {
  x: number;
  y: number;
  text: string;
}

export interface TileBody {
  tx: number;
  ty: number;
  polylines: TilePolyline[];
  labels: TileLabel[];
}

export interface TripClockMsg {
  remDistM: number;
  etaMin: number;
  nowMin: number;
  phoneBat: number;
  screenMode: number;
}

export interface ViewCfgMsg {
  zoomMode: number;
  theme: number;
  brightness: number;
  rotation: number;
}

export interface TrafficSignAlert {
  signType: number; // 1..7
  value: number;
  distM: number;
  sAlertDm: number; // 0xFFFFFFFF = unsnapped
}

export interface TrafficSignMsg {
  speedLimitKmh: number; // 0 = hide
  limitFlags: number;
  alerts: TrafficSignAlert[];
}

export interface LaneInfoMsg {
  lanes: number[];
  flags: number;
  distM: number;
}

export interface StatusMsg {
  protoVer: number;
  hw: number;
  w: number;
  h: number;
  caps: number;
  tileSlots: number;
  tileSlotBytes: number;
  routeCap: number;
  cacheEpoch: number;
}

export interface AckMsg {
  type: number;
  seq: number;
  status: number;
}

export interface TelemetryMsg {
  tMs: number;
  canSpeedCmps: number;
  socPct: number;
  mode: number;
  flags: number;
}

export interface DecodedFrame {
  type: number;
  seq: number;
  body: Uint8Array;
  status: number;
}

export class ByteWriter {
  private buf: Uint8Array;
  private view: DataView;
  private len = 0;

  constructor(initialCap = 256) {
    this.buf = new Uint8Array(initialCap);
    this.view = new DataView(this.buf.buffer);
  }

  private ensure(extra: number): void {
    const need = this.len + extra;
    if (need <= this.buf.length) return;
    let nextCap = this.buf.length * 2;
    while (nextCap < need) nextCap *= 2;
    const next = new Uint8Array(nextCap);
    next.set(this.buf.subarray(0, this.len));
    this.buf = next;
    this.view = new DataView(this.buf.buffer);
  }

  writeU8(v: number): void {
    this.ensure(1);
    this.buf[this.len++] = v & 0xff;
  }

  writeI8(v: number): void {
    this.ensure(1);
    this.view.setInt8(this.len, v);
    this.len += 1;
  }

  writeU16(v: number): void {
    this.ensure(2);
    this.view.setUint16(this.len, v & 0xffff, true);
    this.len += 2;
  }

  writeI16(v: number): void {
    this.ensure(2);
    this.view.setInt16(this.len, v, true);
    this.len += 2;
  }

  writeU32(v: number): void {
    this.ensure(4);
    this.view.setUint32(this.len, v >>> 0, true);
    this.len += 4;
  }

  writeI32(v: number): void {
    this.ensure(4);
    this.view.setInt32(this.len, v | 0, true);
    this.len += 4;
  }

  writeBytes(bytes: Uint8Array): void {
    this.ensure(bytes.length);
    this.buf.set(bytes, this.len);
    this.len += bytes.length;
  }

  finish(): Uint8Array {
    return this.buf.slice(0, this.len);
  }
}

export class ByteReader {
  private bytes: Uint8Array;
  private view: DataView;
  private pos = 0;

  constructor(bytes: Uint8Array) {
    this.bytes = bytes;
    this.view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  }

  get remaining(): number {
    return this.bytes.length - this.pos;
  }

  private check(need: number): void {
    if (this.pos + need > this.bytes.length) {
      throw new Error(`ByteReader underflow: need ${need}, have ${this.remaining}`);
    }
  }

  readU8(): number {
    this.check(1);
    return this.bytes[this.pos++];
  }

  readI8(): number {
    this.check(1);
    const v = this.view.getInt8(this.pos);
    this.pos += 1;
    return v;
  }

  readU16(): number {
    this.check(2);
    const v = this.view.getUint16(this.pos, true);
    this.pos += 2;
    return v;
  }

  readI16(): number {
    this.check(2);
    const v = this.view.getInt16(this.pos, true);
    this.pos += 2;
    return v;
  }

  readU32(): number {
    this.check(4);
    const v = this.view.getUint32(this.pos, true);
    this.pos += 4;
    return v;
  }

  readI32(): number {
    this.check(4);
    const v = this.view.getInt32(this.pos, true);
    this.pos += 4;
    return v;
  }

  readBytes(n: number): Uint8Array {
    this.check(n);
    const slice = this.bytes.subarray(this.pos, this.pos + n);
    this.pos += n;
    return slice;
  }
}

export function crc16Ccitt(data: Uint8Array): number {
  let crc = 0xffff;
  for (let i = 0; i < data.length; i++) {
    crc ^= data[i] << 8;
    for (let b = 0; b < 8; b++) {
      if (crc & 0x8000) {
        crc = ((crc << 1) ^ 0x1021) & 0xffff;
      } else {
        crc = (crc << 1) & 0xffff;
      }
    }
  }
  return crc;
}

export function requiresCrc16(msgType: number, fragTotal: number): boolean {
  return msgType === MSG_ROUTE_CHUNK || msgType === MSG_TILE || fragTotal > 1;
}

export function latLonToMercatorM(lat: number, lon: number): [number, number] {
  const clamped = Math.max(-MAX_MERCATOR_LAT, Math.min(MAX_MERCATOR_LAT, lat));
  const x = EARTH_RADIUS_M * ((lon * Math.PI) / 180.0);
  const y = EARTH_RADIUS_M * Math.log(Math.tan(Math.PI / 4.0 + ((clamped * Math.PI) / 180.0) / 2.0));
  return [x, y];
}

export function mercatorMToLatLon(xm: number, ym: number): [number, number] {
  const lon = ((xm / EARTH_RADIUS_M) * 180.0) / Math.PI;
  const lat = ((2.0 * Math.atan(Math.exp(ym / EARTH_RADIUS_M)) - Math.PI / 2.0) * 180.0) / Math.PI;
  return [lat, lon];
}

export function latLonToUnits(lat: number, lon: number): [number, number] {
  const [xm, ym] = latLonToMercatorM(lat, lon);
  return [Math.round(xm * 2.0), Math.round(ym * 2.0)];
}

export function unitsToLatLon(xU: number, yU: number): [number, number] {
  return mercatorMToLatLon(xU * 0.5, yU * 0.5);
}

export function cosLat0Q15(latDeg: number): number {
  const v = Math.round(Math.cos((latDeg * Math.PI) / 180.0) * 32768.0);
  return Math.max(1, Math.min(32768, v));
}

export function tileIndexOf(coordU: number): number {
  return Math.floor(coordU / 512);
}

export function tileLocalCoord(coordU: number, tileIdx: number): number {
  return coordU - tileIdx * 512;
}

function encodeUtf8NfcLimited(text: string, maxBytes: number): Uint8Array {
  let nfc = typeof text.normalize === 'function' ? text.normalize('NFC') : text;
  let raw = utf8Encode(nfc);
  if (raw.length <= maxBytes) return raw;
  const cps = Array.from(nfc);
  while (cps.length > 0 && raw.length > maxBytes) {
    cps.pop();
    nfc = cps.join('');
    raw = utf8Encode(nfc);
  }
  return raw;
}

export function encodeHello(msg: HelloMsg): Uint8Array {
  const w = new ByteWriter(12);
  w.writeU8(msg.protoVer);
  w.writeU8(msg.flags);
  w.writeU16(msg.cosLat0Q15);
  w.writeU32(msg.phoneMonotonicMs);
  w.writeU32(msg.datasetVer);
  return w.finish();
}

export function decodeHello(body: Uint8Array): HelloMsg {
  const r = new ByteReader(body);
  const res: HelloMsg = {
    protoVer: r.readU8(),
    flags: r.readU8(),
    cosLat0Q15: r.readU16(),
    phoneMonotonicMs: r.readU32(),
    datasetVer: r.readU32(),
  };
  if (r.remaining !== 0) throw new Error('Trailing bytes in HELLO');
  return res;
}

export function encodeManeuver(msg: ManeuverMsg): Uint8Array {
  const raw = encodeUtf8NfcLimited(msg.street, 64);
  const w = new ByteWriter(14 + raw.length);
  w.writeU16(msg.routeId);
  w.writeU32(msg.sTurnDm);
  w.writeU8(msg.type);
  w.writeU8(msg.exitOrMod);
  w.writeU32(msg.sNextDm);
  w.writeU8(msg.nextType);
  w.writeU8(raw.length);
  w.writeBytes(raw);
  return w.finish();
}

export function decodeManeuver(body: Uint8Array): ManeuverMsg {
  const r = new ByteReader(body);
  const routeId = r.readU16();
  const sTurnDm = r.readU32();
  const type = r.readU8();
  const exitOrMod = r.readU8();
  const sNextDm = r.readU32();
  const nextType = r.readU8();
  const nlen = r.readU8();
  if (nlen > 64 || r.remaining < nlen) throw new Error('Invalid MANEUVER name length');
  const street = utf8DecodeStrict(r.readBytes(nlen));
  if (r.remaining !== 0) throw new Error('Trailing bytes in MANEUVER');
  return { routeId, sTurnDm, type, exitOrMod, sNextDm, nextType, street };
}

export function encodePose(msg: PoseMsg): Uint8Array {
  const w = new ByteWriter(22);
  w.writeU16(msg.tMs);
  w.writeI32(msg.x);
  w.writeI32(msg.y);
  w.writeU32(msg.sDm);
  w.writeU16(msg.headingCdeg);
  w.writeU16(msg.speedCmps);
  w.writeI16(msg.yawDdps);
  w.writeU8(msg.hAccM);
  w.writeU8(msg.flags);
  return w.finish();
}

export function decodePose(body: Uint8Array): PoseMsg {
  const r = new ByteReader(body);
  const res: PoseMsg = {
    tMs: r.readU16(),
    x: r.readI32(),
    y: r.readI32(),
    sDm: r.readU32(),
    headingCdeg: r.readU16(),
    speedCmps: r.readU16(),
    yawDdps: r.readI16(),
    hAccM: r.readU8(),
    flags: r.readU8(),
  };
  if (r.remaining !== 0) throw new Error('Trailing bytes in POSE');
  return res;
}

export function encodeRouteChunk(msg: RouteChunkMsg): Uint8Array {
  if (msg.pts.length < 1) throw new Error('Route chunk requires >= 1 point');
  const x0 = Math.round(msg.pts[0][0]) | 0;
  const y0 = Math.round(msg.pts[0][1]) | 0;
  const w = new ByteWriter(16 + msg.pts.length * 3);
  w.writeU16(msg.routeId);
  w.writeU32(msg.s0Dm);
  w.writeI32(x0);
  w.writeI32(y0);
  w.writeU16(msg.pts.length);
  let px = x0;
  let py = y0;
  for (let i = 1; i < msg.pts.length; i++) {
    const ix = Math.round(msg.pts[i][0]) | 0;
    const iy = Math.round(msg.pts[i][1]) | 0;
    const dx = ix - px;
    const dy = iy - py;
    if (dx >= -127 && dx <= 127 && dy >= -127 && dy <= 127) {
      w.writeI8(dx);
      w.writeI8(dy);
    } else {
      const rx = ix - x0;
      const ry = iy - y0;
      if (rx < -32768 || rx > 32767 || ry < -32768 || ry > 32767) {
        throw new Error(`Route escape out of i16 bounds: (${rx}, ${ry})`);
      }
      w.writeU8(0x80);
      w.writeI16(rx);
      w.writeI16(ry);
    }
    px = ix;
    py = iy;
  }
  return w.finish();
}

export function decodeRouteChunk(body: Uint8Array): RouteChunkMsg {
  const r = new ByteReader(body);
  const routeId = r.readU16();
  const s0Dm = r.readU32();
  const x0 = r.readI32();
  const y0 = r.readI32();
  const count = r.readU16();
  if (count < 1) throw new Error('Invalid ROUTE_CHUNK count');
  const pts: Array<[number, number]> = [[x0, y0]];
  let cx = x0;
  let cy = y0;
  for (let i = 1; i < count; i++) {
    const b = r.readU8();
    if (b === 0x80) {
      const rx = r.readI16();
      const ry = r.readI16();
      cx = x0 + rx;
      cy = y0 + ry;
    } else {
      const dx = b >= 128 ? b - 256 : b;
      const dy = r.readI8();
      cx += dx;
      cy += dy;
    }
    pts.push([cx, cy]);
  }
  if (r.remaining !== 0) throw new Error('Trailing bytes in ROUTE_CHUNK');
  return { routeId, s0Dm, pts };
}

export function encodeTileBody(tile: TileBody): Uint8Array {
  const w = new ByteWriter(512);
  w.writeI32(tile.tx);
  w.writeI32(tile.ty);
  w.writeU8(tile.polylines.length);
  w.writeU8(tile.labels.length);

  for (const pl of tile.polylines) {
    if (pl.pts.length < 2 || pl.pts.length > 255) {
      throw new Error(`Tile polyline vertex count out of range: ${pl.pts.length}`);
    }
    const hdr =
      (pl.roadClass & 0x03) |
      (pl.oneway ? 0x04 : 0) |
      (pl.bridge ? 0x08 : 0) |
      (pl.tunnel ? 0x10 : 0) |
      (pl.noMoto ? 0x20 : 0);
    const x0 = Math.round(pl.pts[0][0]);
    const y0 = Math.round(pl.pts[0][1]);
    if (x0 < 0 || x0 > 512 || y0 < 0 || y0 > 512) {
      throw new Error(`Tile start vertex out of 0..512: (${x0}, ${y0})`);
    }
    w.writeU8(hdr);
    w.writeU8(pl.pts.length);
    w.writeU16(x0);
    w.writeU16(y0);
    let px = x0;
    let py = y0;
    for (let i = 1; i < pl.pts.length; i++) {
      const ix = Math.round(pl.pts[i][0]);
      const iy = Math.round(pl.pts[i][1]);
      if (ix < 0 || ix > 512 || iy < 0 || iy > 512) {
        throw new Error(`Tile vertex out of 0..512: (${ix}, ${iy})`);
      }
      const dx = ix - px;
      const dy = iy - py;
      if (dx >= -127 && dx <= 127 && dy >= -127 && dy <= 127) {
        w.writeI8(dx);
        w.writeI8(dy);
      } else {
        w.writeU8(0x80);
        w.writeI16(ix);
        w.writeI16(iy);
      }
      px = ix;
      py = iy;
    }
  }

  for (const lb of tile.labels) {
    const raw = encodeUtf8NfcLimited(lb.text, 48);
    w.writeU16(Math.round(lb.x));
    w.writeU16(Math.round(lb.y));
    w.writeU8(raw.length);
    w.writeBytes(raw);
  }
  return w.finish();
}

export function decodeTileBody(body: Uint8Array): TileBody {
  const r = new ByteReader(body);
  const tx = r.readI32();
  const ty = r.readI32();
  const nPoly = r.readU8();
  const nLabel = r.readU8();
  const polylines: TilePolyline[] = [];
  for (let p = 0; p < nPoly; p++) {
    const hdr = r.readU8();
    const nVtx = r.readU8();
    const x0 = r.readU16();
    const y0 = r.readU16();
    if (nVtx < 2) throw new Error('Tile polyline needs >= 2 vertices');
    const pts: Array<[number, number]> = [[x0, y0]];
    let cx = x0;
    let cy = y0;
    for (let i = 1; i < nVtx; i++) {
      const b = r.readU8();
      if (b === 0x80) {
        cx = r.readI16();
        cy = r.readI16();
      } else {
        const dx = b >= 128 ? b - 256 : b;
        const dy = r.readI8();
        cx += dx;
        cy += dy;
      }
      pts.push([cx, cy]);
    }
    polylines.push({
      roadClass: hdr & 0x03,
      oneway: Boolean(hdr & 0x04),
      bridge: Boolean(hdr & 0x08),
      tunnel: Boolean(hdr & 0x10),
      noMoto: Boolean(hdr & 0x20),
      pts,
    });
  }
  const labels: TileLabel[] = [];
  for (let l = 0; l < nLabel; l++) {
    const x = r.readU16();
    const y = r.readU16();
    const llen = r.readU8();
    if (llen > 48 || r.remaining < llen) throw new Error('Invalid TILE label length');
    const text = utf8DecodeStrict(r.readBytes(llen));
    labels.push({ x, y, text });
  }
  if (r.remaining !== 0) throw new Error('Trailing bytes in TILE');
  return { tx, ty, polylines, labels };
}

export function encodeTripClock(msg: TripClockMsg): Uint8Array {
  const w = new ByteWriter(10);
  w.writeU32(msg.remDistM);
  w.writeU16(msg.etaMin);
  w.writeU16(msg.nowMin);
  w.writeU8(msg.phoneBat);
  w.writeU8(msg.screenMode);
  return w.finish();
}

export function decodeTripClock(body: Uint8Array): TripClockMsg {
  const r = new ByteReader(body);
  const res: TripClockMsg = {
    remDistM: r.readU32(),
    etaMin: r.readU16(),
    nowMin: r.readU16(),
    phoneBat: r.readU8(),
    screenMode: r.readU8(),
  };
  if (r.remaining !== 0) throw new Error('Trailing bytes in TRIP_CLOCK');
  return res;
}

export function encodeViewCfg(msg: ViewCfgMsg): Uint8Array {
  const w = new ByteWriter(4);
  w.writeU8(msg.zoomMode);
  w.writeU8(msg.theme);
  w.writeU8(msg.brightness);
  w.writeU8(msg.rotation);
  return w.finish();
}

export function decodeViewCfg(body: Uint8Array): ViewCfgMsg {
  const r = new ByteReader(body);
  const res: ViewCfgMsg = {
    zoomMode: r.readU8(),
    theme: r.readU8(),
    brightness: r.readU8(),
    rotation: r.readU8(),
  };
  if (r.remaining !== 0) throw new Error('Trailing bytes in VIEW_CFG');
  return res;
}

export function encodeTrafficSign(msg: TrafficSignMsg): Uint8Array {
  if (msg.alerts.length > 3) throw new Error('Max 3 traffic sign alerts');
  const w = new ByteWriter(3 + msg.alerts.length * 8);
  w.writeU8(msg.speedLimitKmh);
  w.writeU8(msg.limitFlags);
  w.writeU8(msg.alerts.length);
  for (const a of msg.alerts) {
    if (a.signType < 1 || a.signType > SIGN_HAZARD_BUMP) {
      throw new Error(`Invalid sign_type: ${a.signType}`);
    }
    w.writeU8(a.signType);
    w.writeU8(a.value);
    w.writeU16(a.distM);
    w.writeU32(a.sAlertDm);
  }
  return w.finish();
}

export function decodeTrafficSign(body: Uint8Array): TrafficSignMsg {
  const r = new ByteReader(body);
  const speedLimitKmh = r.readU8();
  const limitFlags = r.readU8();
  const cnt = r.readU8();
  if (cnt > 3) throw new Error('Invalid traffic sign alert count');
  const alerts: TrafficSignAlert[] = [];
  for (let i = 0; i < cnt; i++) {
    alerts.push({
      signType: r.readU8(),
      value: r.readU8(),
      distM: r.readU16(),
      sAlertDm: r.readU32(),
    });
  }
  if (r.remaining !== 0) throw new Error('Trailing bytes in TRAFFIC_SIGN');
  return { speedLimitKmh, limitFlags, alerts };
}

export function encodeLaneInfo(msg: LaneInfoMsg): Uint8Array {
  if (msg.lanes.length > 8) throw new Error('Max 8 lanes supported');
  const w = new ByteWriter(4 + msg.lanes.length);
  w.writeU8(msg.lanes.length);
  w.writeU8(msg.flags);
  w.writeU16(msg.distM);
  for (const ln of msg.lanes) w.writeU8(ln);
  return w.finish();
}

export function decodeLaneInfo(body: Uint8Array): LaneInfoMsg {
  const r = new ByteReader(body);
  const cnt = r.readU8();
  if (cnt > 8) throw new Error('Invalid LANE_INFO count');
  const flags = r.readU8();
  const distM = r.readU16();
  const lanes: number[] = [];
  for (let i = 0; i < cnt; i++) lanes.push(r.readU8());
  if (r.remaining !== 0) throw new Error('Trailing bytes in LANE_INFO');
  return { lanes, flags, distM };
}

export function encodeStatus(msg: StatusMsg): Uint8Array {
  const w = new ByteWriter(17);
  w.writeU8(msg.protoVer);
  w.writeU8(msg.hw);
  w.writeU16(msg.w);
  w.writeU16(msg.h);
  w.writeU16(msg.caps);
  w.writeU8(msg.tileSlots);
  w.writeU16(msg.tileSlotBytes);
  w.writeU16(msg.routeCap);
  w.writeU32(msg.cacheEpoch);
  return w.finish();
}

export function decodeStatus(body: Uint8Array): StatusMsg {
  const r = new ByteReader(body);
  const res: StatusMsg = {
    protoVer: r.readU8(),
    hw: r.readU8(),
    w: r.readU16(),
    h: r.readU16(),
    caps: r.readU16(),
    tileSlots: r.readU8(),
    tileSlotBytes: r.readU16(),
    routeCap: r.readU16(),
    cacheEpoch: r.readU32(),
  };
  if (r.remaining !== 0) throw new Error('Trailing bytes in STATUS');
  return res;
}

export function encodeAck(msg: AckMsg): Uint8Array {
  const w = new ByteWriter(3);
  w.writeU8(msg.type);
  w.writeU8(msg.seq);
  w.writeU8(msg.status);
  return w.finish();
}

export function decodeAck(body: Uint8Array): AckMsg {
  const r = new ByteReader(body);
  const res: AckMsg = {
    type: r.readU8(),
    seq: r.readU8(),
    status: r.readU8(),
  };
  if (r.remaining !== 0) throw new Error('Trailing bytes in ACK');
  return res;
}

export function encodeTelemetry(msg: TelemetryMsg): Uint8Array {
  const w = new ByteWriter(7);
  w.writeU16(msg.tMs);
  w.writeU16(msg.canSpeedCmps);
  w.writeU8(msg.socPct);
  w.writeU8(msg.mode);
  w.writeU8(msg.flags);
  return w.finish();
}

export function decodeTelemetry(body: Uint8Array): TelemetryMsg {
  const r = new ByteReader(body);
  const res: TelemetryMsg = {
    tMs: r.readU16(),
    canSpeedCmps: r.readU16(),
    socPct: r.readU8(),
    mode: r.readU8(),
    flags: r.readU8(),
  };
  if (r.remaining !== 0) throw new Error('Trailing bytes in TELEMETRY');
  return res;
}

export function splitFrames(
  msgType: number,
  seq: number,
  body: Uint8Array,
  maxFragPayload = MAX_FRAG_PAYLOAD,
): Uint8Array[] {
  if (maxFragPayload < 1 || maxFragPayload > MAX_FRAG_PAYLOAD) {
    throw new Error(`Invalid maxFragPayload: ${maxFragPayload}`);
  }
  const forceCrc = msgType === MSG_ROUTE_CHUNK || msgType === MSG_TILE;
  let totalLen = body.length + (forceCrc ? 2 : 0);
  let fragTotal = totalLen === 0 ? 1 : Math.ceil(totalLen / maxFragPayload);
  if (!forceCrc && fragTotal > 1) {
    totalLen = body.length + 2;
    fragTotal = Math.ceil(totalLen / maxFragPayload);
  }
  if (fragTotal > MAX_FRAGS || totalLen > MAX_MSG_BYTES) {
    throw new Error(`Message too large: totalLen=${totalLen}, fragTotal=${fragTotal}`);
  }

  let payload: Uint8Array;
  if (totalLen === body.length) {
    payload = body;
  } else {
    payload = new Uint8Array(body.length + 2);
    payload.set(body);
    const crc = crc16Ccitt(body);
    payload[body.length] = crc & 0xff;
    payload[body.length + 1] = (crc >> 8) & 0xff;
  }

  const frames: Uint8Array[] = [];
  for (let idx = 0; idx < fragTotal; idx++) {
    const start = idx * maxFragPayload;
    const end = Math.min(payload.length, start + maxFragPayload);
    const chunk = payload.subarray(start, end);
    const frame = new Uint8Array(FRAME_HDR_SIZE + chunk.length);
    frame[0] = msgType & 0xff;
    frame[1] = seq & 0xff;
    frame[2] = ((idx & 0x0f) << 4) | ((fragTotal - 1) & 0x0f);
    frame[3] = chunk.length & 0xff;
    frame.set(chunk, FRAME_HDR_SIZE);
    frames.push(frame);
  }
  return frames;
}

export function frameMessage(
  msgType: number,
  seq: number,
  body: Uint8Array,
  maxFragPayload = MAX_FRAG_PAYLOAD,
): Uint8Array {
  const frames = splitFrames(msgType, seq, body, maxFragPayload);
  let total = 0;
  for (const f of frames) total += f.length;
  const out = new Uint8Array(total);
  let off = 0;
  for (const f of frames) {
    out.set(f, off);
    off += f.length;
  }
  return out;
}

export class FrameStreamDecoder {
  private buf: number[] = [];
  private asmActive = false;
  private asmType = 0;
  private asmSeq = 0;
  private asmTotal = 0;
  private asmNextIdx = 0;
  private asmBuf: number[] = [];

  feed(data: Uint8Array): DecodedFrame[] {
    for (let i = 0; i < data.length; i++) this.buf.push(data[i]);
    const out: DecodedFrame[] = [];

    while (this.buf.length >= FRAME_HDR_SIZE) {
      const mtype = this.buf[0];
      const seq = this.buf[1];
      const fragByte = this.buf[2];
      const flen = this.buf[3];
      if (flen > MAX_FRAG_PAYLOAD) {
        this.buf.splice(0, FRAME_HDR_SIZE);
        this.asmActive = false;
        out.push({ type: mtype, seq, body: new Uint8Array(0), status: ACK_BAD });
        continue;
      }
      if (this.buf.length < FRAME_HDR_SIZE + flen) break;
      const fragData = this.buf.slice(FRAME_HDR_SIZE, FRAME_HDR_SIZE + flen);
      this.buf.splice(0, FRAME_HDR_SIZE + flen);

      const fidx = (fragByte >> 4) & 0x0f;
      const ftot = (fragByte & 0x0f) + 1;
      if (fidx >= ftot || ftot > MAX_FRAGS) {
        this.asmActive = false;
        out.push({ type: mtype, seq, body: new Uint8Array(0), status: ACK_BAD });
        continue;
      }
      if (fidx === 0) {
        this.asmActive = true;
        this.asmType = mtype;
        this.asmSeq = seq;
        this.asmTotal = ftot;
        this.asmNextIdx = 0;
        this.asmBuf = [];
      } else if (
        !this.asmActive ||
        mtype !== this.asmType ||
        seq !== this.asmSeq ||
        ftot !== this.asmTotal ||
        fidx !== this.asmNextIdx
      ) {
        this.asmActive = false;
        out.push({ type: mtype, seq, body: new Uint8Array(0), status: ACK_BAD });
        continue;
      }

      for (let i = 0; i < fragData.length; i++) this.asmBuf.push(fragData[i]);
      this.asmNextIdx += 1;

      if (this.asmNextIdx === this.asmTotal) {
        this.asmActive = false;
        const raw = Uint8Array.from(this.asmBuf);
        if (requiresCrc16(this.asmType, this.asmTotal)) {
          if (raw.length < 2) {
            out.push({ type: this.asmType, seq: this.asmSeq, body: new Uint8Array(0), status: ACK_BAD });
          } else {
            const body = raw.subarray(0, raw.length - 2);
            const rxCrc = raw[raw.length - 2] | (raw[raw.length - 1] << 8);
            if (rxCrc !== crc16Ccitt(body)) {
              out.push({ type: this.asmType, seq: this.asmSeq, body: new Uint8Array(0), status: ACK_CRC_ERR });
            } else {
              out.push({ type: this.asmType, seq: this.asmSeq, body, status: ACK_OK });
            }
          }
        } else {
          out.push({ type: this.asmType, seq: this.asmSeq, body: raw, status: ACK_OK });
        }
      }
    }
    return out;
  }
}

export function hexToBytes(hex: string): Uint8Array {
  if (hex.length % 2 !== 0) throw new Error('Odd hex length');
  const out = new Uint8Array(hex.length / 2);
  for (let i = 0; i < out.length; i++) {
    out[i] = parseInt(hex.slice(i * 2, i * 2 + 2), 16);
  }
  return out;
}

export function bytesToHex(bytes: Uint8Array): string {
  let s = '';
  for (let i = 0; i < bytes.length; i++) {
    s += bytes[i].toString(16).padStart(2, '0');
  }
  return s;
}
