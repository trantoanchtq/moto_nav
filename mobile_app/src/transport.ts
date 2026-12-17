/**
 * MotoNav v2.1 Transport Scheduler:
 * - Priority queue: HELLO / POSE / MANEUVER / TRAFFIC_SIGN / LANE_INFO / ROUTE_CHUNK preempt TILE
 * - Coalesces pending POSE frames so slow BLE never backlogs stale locations
 * - Respects transport flow control (canSendWriteWithoutResponse + maxWriteLen)
 * - Tracks 0x81 STATUS cache_epoch -> flushes sent-tile ledger on ESP reboot
 * - Retries un-ACKed 0x03 ROUTE_CHUNK & 0x04 TILE after 500 ms up to 3 attempts
 */

import {
  ACK_OK,
  FrameStreamDecoder,
  MAX_FRAG_PAYLOAD,
  MSG_ACK,
  MSG_HELLO,
  MSG_LANE_INFO,
  MSG_MANEUVER,
  MSG_POSE,
  MSG_ROUTE_CHUNK,
  MSG_STATUS,
  MSG_TELEMETRY,
  MSG_TILE,
  MSG_TRAFFIC_SIGN,
  MSG_TRIP_CLOCK,
  MSG_VIEW_CFG,
  decodeAck,
  decodeStatus,
  decodeTelemetry,
  encodeHello,
  encodeLaneInfo,
  encodeManeuver,
  encodePose,
  encodeRouteChunk,
  encodeTrafficSign,
  encodeTripClock,
  encodeViewCfg,
  splitFrames,
  type AckMsg,
  type HelloMsg,
  type LaneInfoMsg,
  type ManeuverMsg,
  type PoseMsg,
  type RouteChunkMsg,
  type StatusMsg,
  type TelemetryMsg,
  type TrafficSignMsg,
  type TripClockMsg,
  type ViewCfgMsg,
} from './protocol_v2.ts';

export interface TransportLink {
  readonly name: string;
  isConnected(): boolean;
  maxWriteLen(): number;
  canSendWriteWithoutResponse(): boolean;
  write(bytes: Uint8Array): boolean;
}

const MAX_IN_FLIGHT_RELIABLE = 2;

interface QueuedMessage {
  msgType: number;
  seq: number;
  rawBytes: Uint8Array;
  offset: number;
  body: Uint8Array;
  tileKey: string | null;
  retries: number;
  enqueuedAtMs: number;
}

interface PendingReliable {
  key: string;
  msgType: number;
  seq: number;
  body: Uint8Array;
  tileKey: string | null;
  sentAtMs: number;
  retries: number;
}

export interface SessionEvents {
  onStatus?: (status: StatusMsg, epochChanged: boolean) => void;
  onAck?: (ack: AckMsg) => void;
  onTelemetry?: (telem: TelemetryMsg) => void;
  onReliableFailed?: (msgType: number, seq: number, tileKey: string | null) => void;
}

function concatChunks(chunks: Uint8Array[]): Uint8Array {
  let total = 0;
  for (const c of chunks) total += c.length;
  const out = new Uint8Array(total);
  let off = 0;
  for (const c of chunks) {
    out.set(c, off);
    off += c.length;
  }
  return out;
}

export class MotoNavSession {
  private link: TransportLink;
  private events: SessionEvents;
  private rxDecoder = new FrameStreamDecoder();
  private seq = 1;

  private hiQueue: QueuedMessage[] = [];
  private tileQueue: QueuedMessage[] = [];
  private activeMsg: QueuedMessage | null = null;
  private pending = new Map<string, PendingReliable>();
  private sentTiles = new Set<string>();
  private lastHelloMsg: HelloMsg | null = null;
  private helloSentAtMs = 0;
  private helloRetries = 0;

  lastStatus: StatusMsg | null = null;
  lastTelemetry: TelemetryMsg | null = null;
  lastEpoch: number | null = null;
  txFramesSent = 0;
  txBytesSent = 0;
  retriesIssued = 0;

  constructor(link: TransportLink, events: SessionEvents = {}) {
    this.link = link;
    this.events = events;
  }

  private nextSeq(): number {
    const s = this.seq & 0xff;
    this.seq = (this.seq + 1) & 0xff;
    return s;
  }

  private enqueueMessage(msgType: number, body: Uint8Array, tileKey: string | null = null, nowMs = Date.now()): number {
    const seq = this.nextSeq();
    // Always frame at Protocol v2.1 MAX_FRAG_PAYLOAD (240B) regardless of GATT write MTU
    const frames = splitFrames(msgType, seq, body, MAX_FRAG_PAYLOAD);
    const rawBytes = frames.length === 1 ? frames[0] : concatChunks(frames);

    // Coalesce queued (not-yet-started) POSE messages so ESP always receives the freshest pose
    if (msgType === MSG_POSE) {
      this.hiQueue = this.hiQueue.filter((item) => item.msgType !== MSG_POSE);
    }

    const msg: QueuedMessage = {
      msgType,
      seq,
      rawBytes,
      offset: 0,
      body,
      tileKey,
      retries: 0,
      enqueuedAtMs: nowMs,
    };
    if (msgType === MSG_TILE) this.tileQueue.push(msg);
    else this.hiQueue.push(msg);

    this.flush(nowMs);
    return seq;
  }

  hasTileSent(tx: number, ty: number): boolean {
    return this.sentTiles.has(`${tx},${ty}`);
  }

  pruneSentTilesOutside(txc: number, tyc: number, radius = 1): void {
    const inside = (key: string | null): boolean => {
      if (!key) return true;
      const comma = key.indexOf(',');
      if (comma < 0) return true;
      const tx = parseInt(key.slice(0, comma), 10);
      const ty = parseInt(key.slice(comma + 1), 10);
      return Math.max(Math.abs(tx - txc), Math.abs(ty - tyc)) <= radius;
    };
    for (const key of Array.from(this.sentTiles)) {
      if (!inside(key)) {
        this.sentTiles.delete(key);
      }
    }
    this.tileQueue = this.tileQueue.filter((item) => inside(item.tileKey));
  }

  resetTileCache(): void {
    this.sentTiles.clear();
    this.tileQueue = [];
  }

  resetSession(): void {
    this.rxDecoder = new FrameStreamDecoder();
    this.hiQueue = [];
    this.tileQueue = [];
    this.activeMsg = null;
    this.pending.clear();
    this.sentTiles.clear();
    this.lastStatus = null;
    this.lastTelemetry = null;
    this.lastEpoch = null;
    this.helloSentAtMs = 0;
    this.helloRetries = 0;
  }

  sendHello(msg: HelloMsg, nowMs = Date.now()): number {
    this.lastHelloMsg = msg;
    this.helloSentAtMs = nowMs;
    this.helloRetries = 0;
    return this.enqueueMessage(MSG_HELLO, encodeHello(msg), null, nowMs);
  }

  sendManeuver(msg: ManeuverMsg): number {
    return this.enqueueMessage(MSG_MANEUVER, encodeManeuver(msg));
  }

  sendPose(msg: PoseMsg): number {
    return this.enqueueMessage(MSG_POSE, encodePose(msg));
  }

  sendRouteChunk(msg: RouteChunkMsg, nowMs = Date.now()): number {
    // A newer route replaces the old one: never let a late retry put the old route back on screen
    this.hiQueue = this.hiQueue.filter((item) => item.msgType !== MSG_ROUTE_CHUNK);
    for (const [k, p] of Array.from(this.pending.entries())) {
      if (p.msgType === MSG_ROUTE_CHUNK) this.pending.delete(k);
    }
    return this.enqueueMessage(MSG_ROUTE_CHUNK, encodeRouteChunk(msg), null, nowMs);
  }

  sendRawTile(tx: number, ty: number, tileBody: Uint8Array, force = false, nowMs = Date.now()): number | null {
    const key = `${tx},${ty}`;
    if (!force && this.sentTiles.has(key)) return null;
    this.sentTiles.add(key);
    return this.enqueueMessage(MSG_TILE, tileBody, key, nowMs);
  }

  sendTripClock(msg: TripClockMsg): number {
    return this.enqueueMessage(MSG_TRIP_CLOCK, encodeTripClock(msg));
  }

  sendViewCfg(msg: ViewCfgMsg): number {
    return this.enqueueMessage(MSG_VIEW_CFG, encodeViewCfg(msg));
  }

  sendTrafficSign(msg: TrafficSignMsg): number {
    return this.enqueueMessage(MSG_TRAFFIC_SIGN, encodeTrafficSign(msg));
  }

  sendLaneInfo(msg: LaneInfoMsg): number {
    return this.enqueueMessage(MSG_LANE_INFO, encodeLaneInfo(msg));
  }

  flush(nowMs?: number): number {
    if (!this.link.isConnected()) return 0;
    let sent = 0;
    while (
      this.activeMsg !== null ||
      this.hiQueue.length > 0 ||
      (this.tileQueue.length > 0 && this.pending.size < MAX_IN_FLIGHT_RELIABLE)
    ) {
      if (!this.link.canSendWriteWithoutResponse()) break;
      if (this.activeMsg === null) {
        if (this.hiQueue.length > 0) {
          this.activeMsg = this.hiQueue.shift()!;
        } else if (this.tileQueue.length > 0 && this.pending.size < MAX_IN_FLIGHT_RELIABLE) {
          this.activeMsg = this.tileQueue.shift()!;
        } else {
          break;
        }
      }

      const m = this.activeMsg;
      const maxChunk = Math.max(1, this.link.maxWriteLen());
      const end = Math.min(m.rawBytes.length, m.offset + maxChunk);
      const slice = m.rawBytes.subarray(m.offset, end);
      const accepted = this.link.write(slice);
      if (accepted === false) break;

      m.offset = end;
      this.txBytesSent += slice.length;
      sent += 1;

      if (m.offset >= m.rawBytes.length) {
        this.txFramesSent += 1;
        const ts = nowMs !== undefined ? nowMs : (m.enqueuedAtMs < 1_000_000_000_000 ? m.enqueuedAtMs : Date.now());
        if (m.msgType === MSG_HELLO) {
          this.helloSentAtMs = ts;
        }
        const superseded =
          m.msgType === MSG_ROUTE_CHUNK && this.hiQueue.some((item) => item.msgType === MSG_ROUTE_CHUNK);
        if ((m.msgType === MSG_ROUTE_CHUNK && !superseded) || m.msgType === MSG_TILE) {
          const k = `${m.msgType}:${m.seq}`;
          this.pending.set(k, {
            key: k,
            msgType: m.msgType,
            seq: m.seq,
            body: m.body,
            tileKey: m.tileKey,
            sentAtMs: ts,
            retries: m.retries,
          });
        }
        this.activeMsg = null;
      }
    }
    return sent;
  }

  poll(nowMs = Date.now()): void {
    this.flush(nowMs);
    if (
      this.link.isConnected() &&
      this.lastHelloMsg !== null &&
      this.lastStatus === null &&
      this.helloSentAtMs > 0 &&
      nowMs - this.helloSentAtMs >= 1000 &&
      this.helloRetries < 5
    ) {
      this.helloRetries += 1;
      this.helloSentAtMs = nowMs;
      this.enqueueMessage(MSG_HELLO, encodeHello(this.lastHelloMsg), null, nowMs);
    }

    for (const [k, item] of Array.from(this.pending.entries())) {
      if (nowMs - item.sentAtMs < 500) continue;
      if (item.retries >= 3) {
        this.pending.delete(k);
        if (item.tileKey) this.sentTiles.delete(item.tileKey);
        this.events.onReliableFailed?.(item.msgType, item.seq, item.tileKey);
        continue;
      }
      this.pending.delete(k);
      const nextSeq = this.nextSeq();
      const frames = splitFrames(item.msgType, nextSeq, item.body, MAX_FRAG_PAYLOAD);
      const rawBytes = frames.length === 1 ? frames[0] : concatChunks(frames);
      const qMsg: QueuedMessage = {
        msgType: item.msgType,
        seq: nextSeq,
        rawBytes,
        offset: 0,
        body: item.body,
        tileKey: item.tileKey,
        retries: item.retries + 1,
        enqueuedAtMs: nowMs,
      };
      if (item.msgType === MSG_TILE) this.tileQueue.push(qMsg);
      else this.hiQueue.push(qMsg);
      this.retriesIssued += 1;
    }
    this.flush(nowMs);
  }

  onRxBytes(data: Uint8Array): void {
    const msgs = this.rxDecoder.feed(data);
    let ackCleared = false;
    for (const m of msgs) {
      if (m.status !== ACK_OK) continue;
      if (m.type === MSG_STATUS && m.body.length === 17) {
        const st = decodeStatus(m.body);
        const epochChanged = this.lastEpoch !== null && this.lastEpoch !== st.cacheEpoch;
        if (epochChanged) {
          this.sentTiles.clear();
          this.tileQueue = [];
        }
        this.lastEpoch = st.cacheEpoch;
        this.lastStatus = st;
        this.events.onStatus?.(st, epochChanged);
      } else if (m.type === MSG_ACK && m.body.length === 3) {
        const ack = decodeAck(m.body);
        const k = `${ack.type}:${ack.seq}`;
        const p = this.pending.get(k);
        if (p) {
          if (ack.status === ACK_OK) {
            this.pending.delete(k);
            ackCleared = true;
          } else if (p.tileKey && ack.status !== ACK_OK) {
            this.sentTiles.delete(p.tileKey);
          }
        }
        this.events.onAck?.(ack);
      } else if (m.type === MSG_TELEMETRY && m.body.length === 7) {
        const tel = decodeTelemetry(m.body);
        this.lastTelemetry = tel;
        this.events.onTelemetry?.(tel);
      }
    }
    if (ackCleared) this.flush();
  }

  pendingCount(): number {
    return this.pending.size;
  }

  queuedCount(): number {
    return this.hiQueue.length + this.tileQueue.length;
  }
}
