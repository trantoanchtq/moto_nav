/**
 * MotoNav v2.1 Offline Traffic Signs (0x07), Hanoi Lane Guidance (0x08), & 1-Tap User Pin Collector.
 * Matches build_tiles.py (MNSG binary) and phone_sim.py (LaneDatabase & TrafficSignTracker).
 */

import {
  ByteReader,
  LANE_BUS_BRT,
  LANE_DIR_LEFT,
  LANE_DIR_RIGHT,
  LANE_DIR_STRAIGHT,
  LANE_DIR_UTURN,
  LANE_FLAG_DIVIDER,
  LANE_FLAG_UPCOMING,
  LANE_FORBID_MOTO,
  LANE_MOTO_ONLY,
  LANE_RECOMMENDED,
  SIGN_LIMIT_OVERSPEED,
  SIGN_LIMIT_RESIDENTIAL,
  SIGN_LIMIT_VERIFIED,
  latLonToUnits,
  unitsToLatLon,
  type LaneInfoMsg,
  type TrafficSignAlert,
  type TrafficSignMsg,
} from './protocol_v2.ts';
import { angDiffDeg, headingOfVec, type RouteGeometry } from './nav_engine.ts';

export interface SpeedZoneEntry {
  ax: number;
  ay: number;
  bx: number;
  by: number;
  limitKmh: number;
  flags: number;
}

export interface SignAlertEntry {
  x: number;
  y: number;
  signType: number;
  value: number;
  headingDeg: number; // 65535 = any heading
}

export interface LaneSegmentEntry {
  id: string;
  ax: number;
  ay: number;
  bx: number;
  by: number;
  mPerUnit: number;
  headingDeg: number;
  headingTolDeg: number;
  radiusM: number;
  warnAheadM: number;
  lanes: number[];
  flags: number;
}

export interface UserSignPin {
  id: string;
  signType: number;
  value: number;
  lat: number;
  lon: number;
  headingDeg: number;
  createdAtIso: string;
  note: string;
}

export interface UserLaneDraft {
  id: string;
  road: string;
  startLat: number;
  startLon: number;
  endLat: number;
  endLon: number;
  headingDeg: number;
  lanes: Array<{ dirs: string[]; moto: boolean; recommended: boolean; brt: boolean }>;
  hasDivider: boolean;
  createdAtIso: string;
}

export function parseMnsgBinary(buf: Uint8Array): {
  datasetVer: number;
  speedZones: SpeedZoneEntry[];
  alerts: SignAlertEntry[];
} {
  const r = new ByteReader(buf);
  const magicBytes = r.readBytes(4);
  const magic = String.fromCharCode(magicBytes[0], magicBytes[1], magicBytes[2], magicBytes[3]);
  const ver = r.readU32();
  const datasetVer = r.readU32();
  const nZones = r.readU16();
  const nAlerts = r.readU16();
  if (magic !== 'MNSG' || ver !== 1) {
    throw new Error(`Invalid MNSG header: ${magic} v${ver}`);
  }

  const speedZones: SpeedZoneEntry[] = [];
  for (let i = 0; i < nZones; i++) {
    const ax = r.readI32();
    const ay = r.readI32();
    const bx = r.readI32();
    const by = r.readI32();
    const limitKmh = r.readU8();
    const flags = r.readU8();
    r.readU16(); // reserved
    speedZones.push({ ax, ay, bx, by, limitKmh, flags });
  }

  const alerts: SignAlertEntry[] = [];
  for (let i = 0; i < nAlerts; i++) {
    const x = r.readI32();
    const y = r.readI32();
    const signType = r.readU8();
    const value = r.readU8();
    const headingDeg = r.readU16();
    alerts.push({ x, y, signType, value, headingDeg });
  }
  return { datasetVer, speedZones, alerts };
}

export function parseExtraSignsJson(data: any): {
  speedZones: SpeedZoneEntry[];
  alerts: SignAlertEntry[];
} {
  const speedZones: SpeedZoneEntry[] = [];
  const alerts: SignAlertEntry[] = [];
  for (const z of data?.speed_zones || []) {
    const [ax, ay] = latLonToUnits(Number(z.start_lat), Number(z.start_lon));
    const [bx, by] = latLonToUnits(Number(z.end_lat), Number(z.end_lon));
    const flags =
      (z.in_residential ? SIGN_LIMIT_RESIDENTIAL : 0) |
      (z.verified !== false ? SIGN_LIMIT_VERIFIED : 0);
    speedZones.push({ ax, ay, bx, by, limitKmh: Number(z.speed_limit_kmh) & 0xff, flags });
  }
  for (const a of data?.alerts || []) {
    const [x, y] = latLonToUnits(Number(a.lat), Number(a.lon));
    alerts.push({
      x,
      y,
      signType: Number(a.sign_type),
      value: Number(a.value || 0),
      headingDeg: a.heading_deg !== undefined ? Math.round(Number(a.heading_deg)) & 0xffff : 65535,
    });
  }
  return { speedZones, alerts };
}

export class LaneDatabase {
  readonly segments: LaneSegmentEntry[] = [];

  loadJson(raw: any): void {
    for (const seg of raw?.segments || []) {
      const [ax, ay] = latLonToUnits(Number(seg.start_lat), Number(seg.start_lon));
      const [bx, by] = latLonToUnits(Number(seg.end_lat), Number(seg.end_lon));
      const mPerUnit = 0.5 * Math.cos((Number(seg.start_lat) * Math.PI) / 180.0);
      const lanes: number[] = [];
      for (const ln of (seg.lanes || []).slice(0, 8)) {
        let b = 0;
        for (const d of ln.dirs || []) {
          if (d === 'straight') b |= LANE_DIR_STRAIGHT;
          else if (d === 'left') b |= LANE_DIR_LEFT;
          else if (d === 'right') b |= LANE_DIR_RIGHT;
          else if (d === 'uturn') b |= LANE_DIR_UTURN;
        }
        if (ln.moto === false) b |= LANE_FORBID_MOTO;
        if (ln.recommended) b |= LANE_RECOMMENDED;
        if (ln.brt) b |= LANE_BUS_BRT;
        if (ln.moto_only) b |= LANE_MOTO_ONLY;
        lanes.push(b);
      }
      this.segments.push({
        id: String(seg.id || ''),
        ax,
        ay,
        bx,
        by,
        mPerUnit,
        headingDeg: Number(seg.heading_deg ?? 0),
        headingTolDeg: Number(seg.heading_tol_deg ?? 40),
        radiusM: Number(seg.radius_m ?? 25),
        warnAheadM: Number(seg.warn_ahead_m ?? 100),
        lanes,
        flags: seg.has_divider ? LANE_FLAG_DIVIDER : 0,
      });
    }
  }

  clear(): void {
    this.segments.length = 0;
  }

  match(xU: number, yU: number, headingDeg: number): LaneInfoMsg | null {
    let bestScore = Infinity;
    let bestMsg: LaneInfoMsg | null = null;
    for (const seg of this.segments) {
      if (Math.abs(angDiffDeg(headingDeg, seg.headingDeg)) > seg.headingTolDeg) continue;
      const vx = seg.bx - seg.ax;
      const vy = seg.by - seg.ay;
      const len2 = vx * vx + vy * vy;
      if (len2 === 0) continue;
      const segLenM = Math.hypot(vx, vy) * seg.mPerUnit;
      const tRaw = ((xU - seg.ax) * vx + (yU - seg.ay) * vy) / len2;
      const px = seg.ax + tRaw * vx;
      const py = seg.ay + tRaw * vy;
      const lateralM = Math.hypot(xU - px, yU - py) * seg.mPerUnit;
      if (lateralM > seg.radiusM) continue;

      let score = lateralM;
      let flags = seg.flags;
      let distM = 0;
      if (tRaw < 0.0) {
        const aheadM = -tRaw * segLenM;
        if (aheadM > seg.warnAheadM) continue;
        score += aheadM * 0.1;
        flags |= LANE_FLAG_UPCOMING;
        distM = Math.round(aheadM);
      } else if (tRaw > 1.0) {
        continue;
      }
      if (score < bestScore) {
        bestScore = score;
        bestMsg = { lanes: seg.lanes, flags, distM };
      }
    }
    return bestMsg;
  }
}

function metersPerUnitAt(yU: number): number {
  return 0.5 * Math.max(0.1, Math.cos((unitsToLatLon(0, yU)[0] * Math.PI) / 180.0));
}

export class TrafficSignTracker {
  speedZones: SpeedZoneEntry[] = [];
  alerts: SignAlertEntry[] = [];
  private zoneBuckets = new Map<string, number[]>();
  private alertBuckets = new Map<string, number[]>();

  private static bucketCoord(u: number): number {
    return Math.floor(u / 512.0);
  }

  private indexZone(idx: number, z: SpeedZoneEntry): void {
    const pad = 64; // >25m matching corridor margin
    const tx0 = TrafficSignTracker.bucketCoord(Math.min(z.ax, z.bx) - pad);
    const tx1 = TrafficSignTracker.bucketCoord(Math.max(z.ax, z.bx) + pad);
    const ty0 = TrafficSignTracker.bucketCoord(Math.min(z.ay, z.by) - pad);
    const ty1 = TrafficSignTracker.bucketCoord(Math.max(z.ay, z.by) + pad);
    for (let tx = tx0; tx <= tx1; tx++) {
      for (let ty = ty0; ty <= ty1; ty++) {
        const k = `${tx},${ty}`;
        let arr = this.zoneBuckets.get(k);
        if (!arr) {
          arr = [];
          this.zoneBuckets.set(k, arr);
        }
        arr.push(idx);
      }
    }
  }

  private indexAlert(idx: number, a: SignAlertEntry): void {
    const k = `${TrafficSignTracker.bucketCoord(a.x)},${TrafficSignTracker.bucketCoord(a.y)}`;
    let arr = this.alertBuckets.get(k);
    if (!arr) {
      arr = [];
      this.alertBuckets.set(k, arr);
    }
    arr.push(idx);
  }

  clear(): void {
    this.speedZones = [];
    this.alerts = [];
    this.zoneBuckets.clear();
    this.alertBuckets.clear();
  }

  private addAlert(a: SignAlertEntry): void {
    const bx = TrafficSignTracker.bucketCoord(a.x);
    const by = TrafficSignTracker.bucketCoord(a.y);
    const maxDistU = 25.0 / metersPerUnitAt(a.y);
    const maxDist2 = maxDistU * maxDistU;
    for (let dx = -1; dx <= 1; dx++) {
      for (let dy = -1; dy <= 1; dy++) {
        const idxs = this.alertBuckets.get(`${bx + dx},${by + dy}`);
        if (!idxs) continue;
        for (const i of idxs) {
          const ex = this.alerts[i];
          if (ex.signType !== a.signType) continue;
          const ddx = a.x - ex.x;
          const ddy = a.y - ex.y;
          if (ddx * ddx + ddy * ddy > maxDist2) continue;
          if (
            ex.headingDeg === 65535 ||
            (a.headingDeg !== 65535 && Math.abs(angDiffDeg(a.headingDeg, ex.headingDeg)) <= 45.0)
          ) {
            return;
          }
        }
      }
    }
    const idx = this.alerts.length;
    this.alerts.push(a);
    this.indexAlert(idx, a);
  }

  loadMnsg(buf: Uint8Array): void {
    const parsed = parseMnsgBinary(buf);
    for (const z of parsed.speedZones) {
      const idx = this.speedZones.length;
      this.speedZones.push(z);
      this.indexZone(idx, z);
    }
    for (const a of parsed.alerts) {
      this.addAlert(a);
    }
  }

  loadExtraJson(raw: any): void {
    const parsed = parseExtraSignsJson(raw);
    for (const z of parsed.speedZones) {
      const idx = this.speedZones.length;
      this.speedZones.push(z);
      this.indexZone(idx, z);
    }
    for (const a of parsed.alerts) {
      this.addAlert(a);
    }
  }

  /** Drops one alert (undo of a mistaken 1-tap pin). */
  removeAlert(signType: number, x: number, y: number): void {
    const k = `${TrafficSignTracker.bucketCoord(x)},${TrafficSignTracker.bucketCoord(y)}`;
    const arr = this.alertBuckets.get(k);
    if (!arr) return;
    const at = arr.findIndex((i) => {
      const a = this.alerts[i];
      return a.signType === signType && a.x === x && a.y === y;
    });
    if (at >= 0) arr.splice(at, 1);
  }

  evaluate(
    xU: number,
    yU: number,
    headingDeg: number,
    speedMps: number,
    route: RouteGeometry | null,
    sCurM: number | null,
    snapped: boolean,
  ): TrafficSignMsg {
    const mPerU = route ? route.mPerUnit : metersPerUnitAt(yU);
    const bx = TrafficSignTracker.bucketCoord(xU);
    const by = TrafficSignTracker.bucketCoord(yU);

    // 1. Closest heading-aligned speed zone from spatial bucket (0 = unknown -> hide)
    let speedLimitKmh = 0;
    let limitFlags = 0;
    let bestZoneScore = Infinity;
    const candZoneIdxs = this.zoneBuckets.get(`${bx},${by}`);
    if (candZoneIdxs) {
      for (const zi of candZoneIdxs) {
        const z = this.speedZones[zi];
        const vx = z.bx - z.ax;
        const vy = z.by - z.ay;
        const len2 = vx * vx + vy * vy;
        if (len2 === 0) continue;
        const t = Math.max(0.0, Math.min(1.0, ((xU - z.ax) * vx + (yU - z.ay) * vy) / len2));
        const px = z.ax + t * vx;
        const py = z.ay + t * vy;
        const dM = Math.hypot(xU - px, yU - py) * mPerU;
        if (dM <= 25.0) {
          const segHdg = headingOfVec(vx, vy);
          const dirDiff = Math.min(
            Math.abs(angDiffDeg(headingDeg, segHdg)),
            Math.abs(angDiffDeg(headingDeg, (segHdg + 180.0) % 360.0)),
          );
          const score = dM + (dirDiff > 55.0 ? 20.0 : 0.0);
          if (score < bestZoneScore) {
            bestZoneScore = score;
            speedLimitKmh = z.limitKmh;
            limitFlags = z.flags;
          }
        }
      }
    }

    const vKmh = speedMps * 3.6;
    if (speedLimitKmh > 0 && vKmh > speedLimitKmh + 3.0) {
      limitFlags |= SIGN_LIMIT_OVERSPEED;
    }

    // 2. Forward alerts within <= 400m (5x5 bucket window covers >512m around rider)
    const matched: TrafficSignAlert[] = [];
    for (let dx = -2; dx <= 2; dx++) {
      for (let dy = -2; dy <= 2; dy++) {
        const aIdxs = this.alertBuckets.get(`${bx + dx},${by + dy}`);
        if (!aIdxs) continue;
        for (const ai of aIdxs) {
          const a = this.alerts[ai];
          if (a.headingDeg !== 65535 && Math.abs(angDiffDeg(headingDeg, a.headingDeg)) > 45.0) {
            continue;
          }
          if (snapped && route !== null && sCurM !== null) {
            const cand = route.findSnapCandidates(
              a.x,
              a.y,
              Math.max(0.0, sCurM - 15.0),
              Math.min(route.totalM, sCurM + 400.0),
            );
            if (!cand || cand.distM > 25.0) continue;
            const remM = cand.sProjM - sCurM;
            if (remM < -15.0 || remM > 400.0) continue;
            matched.push({
              signType: a.signType,
              value: a.value,
              distM: Math.max(0, Math.round(remM)),
              sAlertDm: Math.round(cand.sProjM * 10.0) >>> 0,
            });
          } else {
            const dxU = a.x - xU;
            const dyU = a.y - yU;
            const distM = Math.hypot(dxU, dyU) * mPerU;
            if (distM > 400.0 || distM < 1.0) continue;
            const bearing = headingOfVec(dxU, dyU);
            if (Math.abs(angDiffDeg(headingDeg, bearing)) >= 45.0) continue;
            matched.push({
              signType: a.signType,
              value: a.value,
              distM: Math.round(distM),
              sAlertDm: 0xffffffff,
            });
          }
        }
      }
    }

    matched.sort((a, b) => a.distM - b.distM);
    return {
      speedLimitKmh,
      limitFlags,
      alerts: matched.slice(0, 3),
    };
  }
}

/** 1-tap Hanoi field recorder compatible with build_tiles.py --extra-signs & hanoi_lanes.json */
export class UserPinStore {
  private signPins: UserSignPin[] = [];
  private laneDrafts: UserLaneDraft[] = [];

  addSignPin(signType: number, value: number, lat: number, lon: number, headingDeg: number, note = ''): UserSignPin {
    const pin: UserSignPin = {
      id: `pin_${Date.now()}_${this.signPins.length + 1}`,
      signType,
      value,
      lat,
      lon,
      headingDeg: Math.round(headingDeg),
      createdAtIso: new Date().toISOString(),
      note,
    };
    this.signPins.push(pin);
    return pin;
  }

  addLaneDraft(draft: Omit<UserLaneDraft, 'id' | 'createdAtIso'>): UserLaneDraft {
    const entry: UserLaneDraft = {
      ...draft,
      id: `lane_${Date.now()}_${this.laneDrafts.length + 1}`,
      createdAtIso: new Date().toISOString(),
    };
    this.laneDrafts.push(entry);
    return entry;
  }

  restoreSignPins(pins: UserSignPin[]): void {
    this.signPins = [...pins];
  }

  removeLastSignPin(): UserSignPin | undefined {
    return this.signPins.pop();
  }

  getSignPins(): UserSignPin[] {
    return [...this.signPins];
  }

  getLaneDrafts(): UserLaneDraft[] {
    return [...this.laneDrafts];
  }

  exportExtraSignsJson(): string {
    return JSON.stringify(
      {
        schema_version: 1,
        note: 'Captured on road via MotoNav iOS 1-tap recorder',
        speed_zones: [],
        alerts: this.signPins.map((p) => ({
          id: p.id,
          sign_type: p.signType,
          value: p.value,
          lat: p.lat,
          lon: p.lon,
          heading_deg: p.headingDeg,
          source: 'user_1tap_ios',
          note: p.note,
        })),
      },
      null,
      2,
    );
  }

  exportLaneDraftJson(): string {
    return JSON.stringify(
      {
        schema_version: 1,
        note: 'Captured on road via MotoNav iOS 1-tap lane marker',
        segments: this.laneDrafts.map((d) => ({
          id: d.id,
          road: d.road,
          start_lat: d.startLat,
          start_lon: d.startLon,
          end_lat: d.endLat,
          end_lon: d.endLon,
          heading_deg: d.headingDeg,
          heading_tol_deg: 40,
          radius_m: 25,
          warn_ahead_m: 100,
          has_divider: d.hasDivider,
          source: 'user_1tap_ios',
          lanes: d.lanes,
        })),
      },
      null,
      2,
    );
  }
}

export interface ValidatedLivePack {
  lanes: any;
  signs: any;
  updatedAt: string;
  laneCount: number;
  alertCount: number;
  speedZoneCount: number;
}

/** Return true when a downloaded live pack is at least as new as bundled data. */
export function isLivePackFresh(packUpdatedAt: string, bundledUpdatedAt: string): boolean {
  const p = Date.parse(packUpdatedAt);
  const b = Date.parse(bundledUpdatedAt);
  return Number.isFinite(p) && Number.isFinite(b) && p >= b;
}

/** Validate a fetched hanoi_live_pack.json before saving or hot-reloading into memory. */
export function validateLivePack(raw: any): ValidatedLivePack {
  if (!raw || typeof raw !== 'object') {
    throw new Error('Gói dữ liệu không đúng định dạng JSON');
  }
  const lanes = raw.lanes;
  const signs = raw.signs;
  if (!lanes || typeof lanes !== 'object' || !Array.isArray(lanes.segments)) {
    throw new Error('Thiếu danh sách lanes.segments');
  }
  if (!signs || typeof signs !== 'object' || !Array.isArray(signs.alerts)) {
    throw new Error('Thiếu danh sách signs.alerts');
  }
  if (signs.speed_zones !== undefined && !Array.isArray(signs.speed_zones)) {
    throw new Error('signs.speed_zones phải là mảng');
  }
  for (const seg of lanes.segments) {
    if (!seg || typeof seg !== 'object' || !Array.isArray(seg.lanes)) {
      throw new Error('Mục làn đường không hợp lệ');
    }
  }
  for (const al of signs.alerts) {
    if (!al || typeof al !== 'object' || typeof al.lat !== 'number' || typeof al.lon !== 'number') {
      throw new Error('Mục cảnh báo thiếu tọa độ lat/lon');
    }
  }
  return {
    lanes,
    signs: {
      schema_version: Number(signs.schema_version || 1),
      speed_zones: Array.isArray(signs.speed_zones) ? signs.speed_zones : [],
      alerts: signs.alerts,
    },
    updatedAt: typeof raw.updated_at === 'string' ? raw.updated_at : '',
    laneCount: lanes.segments.length,
    alertCount: signs.alerts.length,
    speedZoneCount: Array.isArray(signs.speed_zones) ? signs.speed_zones.length : 0,
  };
}
