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
  write(bytes: Uint8Array): void | Promise<void>;
}

interface QueuedFrameChunk {
  msgType: number;
  bytes: Uint8Array;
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

export class MotoNavSession {
  private link: TransportLink;
  private events: SessionEvents;
  private rxDecoder = new FrameStreamDecoder();
  private seq = 1;

  private hiQueue: QueuedFrameChunk[] = [];
  private tileQueue: QueuedFrameChunk[] = [];
  private pending = new Map<string, PendingReliable>();
  private sentTiles = new Set<string>();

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

  private effectiveFragPayload(): number {
    const mtuPay = Math.max(16, this.link.maxWriteLen() - 4);
    return Math.min(MAX_FRAG_PAYLOAD, mtuPay);
  }

  private enqueueMessage(msgType: number, body: Uint8Array, tileKey: string | null = null, nowMs = Date.now()): number {
    const seq = this.nextSeq();
    const fragCap = this.effectiveFragPayload();
    const frames = splitFrames(msgType, seq, body, fragCap);

    // Coalesce unsent POSE chunks so ESP always receives the freshest pose
    if (msgType === MSG_POSE) {
      this.hiQueue = this.hiQueue.filter((item) => item.msgType !== MSG_POSE);
    }

    const q = msgType === MSG_TILE ? this.tileQueue : this.hiQueue;
    for (const f of frames) q.push({ msgType, bytes: f });

    if (msgType === MSG_ROUTE_CHUNK || msgType === MSG_TILE) {
      const k = `${msgType}:${seq}`;
      this.pending.set(k, { key: k, msgType, seq, body, tileKey, sentAtMs: nowMs, retries: 0 });
    }
    this.flush();
    return seq;
  }

  hasTileSent(tx: number, ty: number): boolean {
    return this.sentTiles.has(`${tx},${ty}`);
  }

  resetTileCache(): void {
    this.sentTiles.clear();
    this.tileQueue = [];
  }

  sendHello(msg: HelloMsg): number {
    return this.enqueueMessage(MSG_HELLO, encodeHello(msg));
  }

  sendManeuver(msg: ManeuverMsg): number {
    return this.enqueueMessage(MSG_MANEUVER, encodeManeuver(msg));
  }

  sendPose(msg: PoseMsg): number {
    return this.enqueueMessage(MSG_POSE, encodePose(msg));
  }

  sendRouteChunk(msg: RouteChunkMsg, nowMs = Date.now()): number {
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

  flush(): number {
    if (!this.link.isConnected()) return 0;
    let sent = 0;
    while (this.hiQueue.length > 0 || this.tileQueue.length > 0) {
      if (!this.link.canSendWriteWithoutResponse()) break;
      const item = this.hiQueue.length > 0 ? this.hiQueue.shift()! : this.tileQueue.shift()!;
      this.link.write(item.bytes);
      this.txFramesSent += 1;
      this.txBytesSent += item.bytes.length;
      sent += 1;
    }
    return sent;
  }

  poll(nowMs = Date.now()): void {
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
      const frames = splitFrames(item.msgType, nextSeq, item.body, this.effectiveFragPayload());
      const q = item.msgType === MSG_TILE ? this.tileQueue : this.hiQueue;
      for (const f of frames) q.push({ msgType: item.msgType, bytes: f });
      const newKey = `${item.msgType}:${nextSeq}`;
      this.pending.set(newKey, {
        ...item,
        key: newKey,
        seq: nextSeq,
        sentAtMs: nowMs,
        retries: item.retries + 1,
      });
      this.retriesIssued += 1;
    }
    this.flush();
  }

  onRxBytes(data: Uint8Array): void {
    const msgs = this.rxDecoder.feed(data);
    for (const m of msgs) {
      if (m.status !== ACK_OK) continue;
      if (m.type === MSG_STATUS && m.body.length === 17) {
        const st = decodeStatus(m.body);
        const epochChanged = this.lastEpoch !== null && this.lastEpoch !== st.cacheEpoch;
        if (epochChanged || this.lastEpoch === null) {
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
  }

  pendingCount(): number {
    return this.pending.size;
  }

  queuedCount(): number {
    return this.hiQueue.length + this.tileQueue.length;
  }
}
