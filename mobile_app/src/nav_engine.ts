/**
 * MotoNav v2.1 Section 4.3 Heading / Snap / Off-Route State Machine.
 * - 3-layer split: RawGpsFix -> NavEstimate -> PoseMsg
 * - Zero phone compass: pure GPS course + circular (cos, sin) filter + route tangent lookahead
 * - Monotonic snap window + raw-fix off-route detection + single in-flight reroute w/ 10s cooldown
 */

import {
  FLAG_GPS_OK,
  FLAG_HAS_ROUTE,
  FLAG_OFF_ROUTE,
  FLAG_SNAPPED,
  FLAG_STOPPED,
  FLAG_TUNNEL,
  MAN_ARRIVE,
  tileIndexOf,
  type PoseMsg,
} from './protocol_v2.ts';

export type MotionState = 'STOPPED' | 'SLOW' | 'MOVING';
export type GpsMode = 'off' | 'standby' | 'full';

export function gpsMode(s: {
  wantLink: boolean;
  linkOn: boolean;
  lostForMs: number;
  hasRealRoute: boolean;
  waiting: boolean;
}): GpsMode {
  if (s.hasRealRoute || s.waiting) return 'full';
  if (!s.wantLink) return 'off';
  if (s.linkOn || s.lostForMs < 120_000) return 'full';
  return 'standby';
}

export function hasArrived(
  est: Pick<NavEstimate, 'gpsOk' | 'stopped' | 'offRoute'>,
  sM: number,
  totalM: number,
): boolean {
  return est.gpsOk && totalM - sM <= 30.0 && (est.stopped || est.offRoute);
}

export interface RouteManeuver {
  sTurnM: number;
  type: number;
  exitOrMod: number;
  street: string;
}

export interface RawGpsFix {
  tS: number;
  xU: number;
  yU: number;
  speedMps: number;
  courseDeg: number; // < 0 means unknown
  courseAccDeg: number;
  hAccM: number;
  gpsOk: boolean;
}

export interface NavEstimate {
  state: MotionState;
  xU: number;
  yU: number;
  headingDeg: number;
  speedMps: number;
  sM: number | null;
  snapped: boolean;
  offRoute: boolean;
  stopped: boolean;
  gpsOk: boolean;
  rerouteTriggered: boolean;
}

export interface SnapCandidate {
  distM: number;
  sProjM: number;
  tangentDeg: number;
}

export function wrapDeg(d: number): number {
  const m = d % 360.0;
  return m < 0 ? m + 360.0 : m;
}

export function angDiffDeg(a: number, b: number): number {
  const m = (((a - b + 180.0) % 360.0) + 360.0) % 360.0;
  return m - 180.0;
}

export function headingOfVec(dx: number, dy: number): number {
  if (dx === 0 && dy === 0) return 0.0;
  return wrapDeg((Math.atan2(dx, dy) * 180.0) / Math.PI);
}

function splitLongLegs(ptsU: Array<[number, number]>, maxU: number): Array<[number, number]> {
  const out: Array<[number, number]> = [ptsU[0]];
  for (let i = 0; i < ptsU.length - 1; i++) {
    const [ax, ay] = ptsU[i];
    const [bx, by] = ptsU[i + 1];
    const len = Math.hypot(bx - ax, by - ay);
    const steps = Math.max(1, Math.ceil(len / maxU));
    for (let k = 1; k < steps; k++) {
      const t = k / steps;
      out.push([Math.round(ax + (bx - ax) * t), Math.round(ay + (by - ay) * t)]);
    }
    out.push([bx, by]);
  }
  return out;
}

export class RouteGeometry {
  readonly routeId: number;
  readonly ptsU: Array<[number, number]>;
  readonly cosLat: number;
  readonly mPerUnit: number;
  readonly sM: number[];
  readonly totalM: number;
  readonly maneuvers: RouteManeuver[];

  constructor(
    routeId: number,
    ptsU: Array<[number, number]>,
    cosLat: number,
    maneuvers?: RouteManeuver[],
  ) {
    if (ptsU.length < 2) throw new Error('RouteGeometry requires >= 2 points');
    this.routeId = routeId;
    this.cosLat = cosLat;
    this.mPerUnit = 0.5 * cosLat;
    this.ptsU = splitLongLegs(ptsU, 250.0 / this.mPerUnit);
    this.sM = [0.0];
    let acc = 0.0;
    for (let i = 0; i < this.ptsU.length - 1; i++) {
      const a = this.ptsU[i];
      const b = this.ptsU[i + 1];
      acc += Math.hypot(b[0] - a[0], b[1] - a[1]) * this.mPerUnit;
      this.sM.push(acc);
    }
    this.totalM = acc;
    this.maneuvers =
      maneuvers && maneuvers.length > 0
        ? maneuvers
        : [{ sTurnM: Math.max(30.0, acc * 0.55), type: 7, exitOrMod: 0, street: 'ĐƯỜNG NGUYỄN HỮU CẢNH' }];
  }

  sampleAtS(s: number): [number, number, number] {
    if (s <= 0.0) {
      const [a, b] = [this.ptsU[0], this.ptsU[1]];
      return [a[0], a[1], headingOfVec(b[0] - a[0], b[1] - a[1])];
    }
    if (s >= this.totalM) {
      const n = this.ptsU.length;
      const [a, b] = [this.ptsU[n - 2], this.ptsU[n - 1]];
      return [b[0], b[1], headingOfVec(b[0] - a[0], b[1] - a[1])];
    }
    for (let i = 0; i < this.sM.length - 1; i++) {
      if (this.sM[i] <= s && s <= this.sM[i + 1]) {
        const ds = Math.max(1e-6, this.sM[i + 1] - this.sM[i]);
        const t = (s - this.sM[i]) / ds;
        const a = this.ptsU[i];
        const b = this.ptsU[i + 1];
        return [
          a[0] + t * (b[0] - a[0]),
          a[1] + t * (b[1] - a[1]),
          headingOfVec(b[0] - a[0], b[1] - a[1]),
        ];
      }
    }
    const last = this.ptsU[this.ptsU.length - 1];
    return [last[0], last[1], 0.0];
  }

  findSnapCandidates(
    xU: number,
    yU: number,
    sMin: number,
    sMax: number,
    hdgDeg: number | null = null,
  ): SnapCandidate | null {
    let best: SnapCandidate | null = null;
    let bestScore = Infinity;
    for (let i = 0; i < this.ptsU.length - 1; i++) {
      const s0 = this.sM[i];
      const s1 = this.sM[i + 1];
      if (s1 < sMin || s0 > sMax) continue;
      const [ax, ay] = this.ptsU[i];
      const [bx, by] = this.ptsU[i + 1];
      const vx = bx - ax;
      const vy = by - ay;
      const len2 = vx * vx + vy * vy;
      const t = len2 === 0 ? 0.0 : Math.max(0.0, Math.min(1.0, ((xU - ax) * vx + (yU - ay) * vy) / len2));
      const px = ax + t * vx;
      const py = ay + t * vy;
      const sProjM = s0 + t * (s1 - s0);
      if (sProjM < sMin || sProjM > sMax) continue;
      const distM = Math.hypot(xU - px, yU - py) * this.mPerUnit;
      const tangentDeg = headingOfVec(vx, vy);
      const score = distM + (hdgDeg !== null && Math.abs(angDiffDeg(hdgDeg, tangentDeg)) > 45.0 ? 20.0 : 0.0);
      if (!best || score < bestScore) {
        bestScore = score;
        best = { distM, sProjM, tangentDeg };
      }
    }
    return best;
  }

  activeManeuver(sCurM: number): RouteManeuver {
    for (const m of this.maneuvers) {
      if (m.sTurnM >= sCurM - 8.0) return m;
    }
    return { sTurnM: this.totalM, type: MAN_ARRIVE, exitOrMod: 0, street: 'Đích đến' };
  }

  nextManeuver(sCurM: number): RouteManeuver | null {
    let skippedFirst = false;
    for (const m of this.maneuvers) {
      if (m.sTurnM >= sCurM - 8.0) {
        if (!skippedFirst) {
          skippedFirst = true;
        } else {
          return m;
        }
      }
    }
    return null;
  }

  /**
   * Index range [start, end) of the route slice to send to the display around sCurM.
   * ROUTE_CHUNK stores points as i16 offsets from the first one, so a slice must also
   * stay within ~15 km of its start or encodeRouteChunk throws.
   */
  routeWindow(sCurM: number, maxPts = 700): [number, number] {
    const n = this.ptsU.length;
    const target = Math.max(0.0, sCurM - 50.0);
    let start = 0;
    while (start < n - 2 && this.sM[start + 1] <= target) start++;
    const [x0, y0] = this.ptsU[start];
    let end = start + 1;
    while (
      end < n &&
      end - start < maxPts &&
      Math.abs(this.ptsU[end][0] - x0) <= 32000 &&
      Math.abs(this.ptsU[end][1] - y0) <= 32000
    ) {
      end++;
    }
    return [start, end];
  }

  /** True once the rider is past the middle of a sent window that does not reach the destination. */
  isWindowStale([start, end]: [number, number], sCurM: number): boolean {
    if (end >= this.ptsU.length) return false;
    return sCurM > (this.sM[start] + this.sM[end - 1]) / 2;
  }

  /** Returns deduplicated [tx, ty] tiles inside corridor [sCurM - backM, sCurM + aheadM]. */
  tilesAlongCorridor(sCurM: number, aheadM = 600.0, backM = 150.0): Array<[number, number]> {
    const sStart = Math.max(0.0, sCurM - backM);
    const sEnd = Math.min(this.totalM, sCurM + aheadM);
    const seen = new Set<string>();
    const out: Array<[number, number]> = [];
    for (let s = sStart; s <= sEnd + 1e-3; s += 80.0) {
      const [x, y] = this.sampleAtS(Math.min(s, sEnd));
      const tx = tileIndexOf(Math.round(x));
      const ty = tileIndexOf(Math.round(y));
      for (let dx = -1; dx <= 1; dx++) {
        for (let dy = -1; dy <= 1; dy++) {
          const kx = tx + dx;
          const ky = ty + dy;
          const key = `${kx},${ky}`;
          if (!seen.has(key)) {
            seen.add(key);
            out.push([kx, ky]);
          }
        }
      }
    }
    return out;
  }
}

export class HeadingSnapStateMachine {
  route: RouteGeometry | null;
  state: MotionState = 'STOPPED';
  private lowVSince: number | null = null;
  private highVSince: number | null = null;
  private stopAnchorU: [number, number] | null = null;

  private vecX = 0.0;
  private vecY = 1.0;
  private lockedHdgDeg = 0.0;
  private lastFix: RawGpsFix | null = null;
  private measHdgDeg = 0.0;

  snapped = false;
  sPrevM = 0.0;
  private unsnapStrikes = 0;
  private offrouteDistStrikes = 0;
  private offrouteTurnStrikes = 0;
  private wrongWaySinceS: number | null = null;
  private onRouteRecoveryStrikes = 0;
  offRoute = false;
  private lastRerouteT = -999.0;
  private rerouteInFlight = false;
  private rerouteTries = 0;

  constructor(route: RouteGeometry | null = null) {
    this.route = route;
  }

  setRoute(route: RouteGeometry | null): void {
    this.route = route;
    this.snapped = false;
    this.sPrevM = 0.0;
    this.unsnapStrikes = 0;
    this.offrouteDistStrikes = 0;
    this.offrouteTurnStrikes = 0;
    this.wrongWaySinceS = null;
    this.onRouteRecoveryStrikes = 0;
    this.offRoute = false;
    this.rerouteInFlight = false;
  }

  markRerouteFailed(): void {
    this.rerouteInFlight = false;
  }

  private tryReroute(tS: number): boolean {
    const waitS = Math.min(60.0, 10.0 * 2 ** Math.max(0, this.rerouteTries - 1));
    if (this.rerouteInFlight || tS - this.lastRerouteT < waitS) return false;
    this.rerouteInFlight = true;
    this.lastRerouteT = tS;
    this.rerouteTries += 1;
    return true;
  }

  private filterHeading(targetDeg: number, dt: number, tauS: number): number {
    const alpha = tauS <= 0.0 ? 1.0 : 1.0 - Math.exp(-Math.max(0.01, dt) / tauS);
    const rad = (targetDeg * Math.PI) / 180.0;
    const tx = Math.sin(rad);
    const ty = Math.cos(rad);
    this.vecX = (1.0 - alpha) * this.vecX + alpha * tx;
    this.vecY = (1.0 - alpha) * this.vecY + alpha * ty;
    const mag = Math.hypot(this.vecX, this.vecY);
    if (mag > 1e-4) {
      this.vecX /= mag;
      this.vecY /= mag;
      this.lockedHdgDeg = headingOfVec(this.vecX, this.vecY);
    }
    return this.lockedHdgDeg;
  }

  step(fix: RawGpsFix): NavEstimate {
    const dt = this.lastFix === null ? 1.0 : Math.max(0.05, fix.tS - this.lastFix.tS);
    const vKmh = fix.speedMps * 3.6;

    if (!fix.gpsOk) {
      this.wrongWaySinceS = null;
      return {
        state: this.state,
        xU: fix.xU,
        yU: fix.yU,
        headingDeg: this.lockedHdgDeg,
        speedMps: 0.0,
        sM: this.snapped ? this.sPrevM : null,
        snapped: this.snapped,
        offRoute: this.offRoute,
        stopped: this.state === 'STOPPED',
        gpsOk: false,
        rerouteTriggered: false,
      };
    }

    // Independent measured heading (never derived from locked route tangent!)
    if (fix.courseDeg >= 0.0 && fix.courseAccDeg <= 30.0 && vKmh >= 4.0) {
      this.measHdgDeg = fix.courseDeg;
    } else if (this.lastFix !== null) {
      const dxU = fix.xU - this.lastFix.xU;
      const dyU = fix.yU - this.lastFix.yU;
      if (Math.hypot(dxU, dyU) >= 4.0) {
        this.measHdgDeg = headingOfVec(dxU, dyU);
      }
    }

    // 1. Motion state machine with hysteresis
    if (this.state !== 'STOPPED') {
      if (vKmh < 4.0) {
        if (this.lowVSince === null) this.lowVSince = fix.tS;
        if (fix.tS - this.lowVSince >= 1.0) {
          this.state = 'STOPPED';
          this.stopAnchorU = [fix.xU, fix.yU];
          this.highVSince = null;
        }
      } else {
        this.lowVSince = null;
        this.stopAnchorU = null;
        this.state = vKmh <= 10.0 ? 'SLOW' : 'MOVING';
      }
    } else {
      if (this.stopAnchorU === null) {
        this.stopAnchorU = [fix.xU, fix.yU];
      }
      const mU = this.route ? this.route.mPerUnit : 0.49;
      const movedM = Math.hypot(fix.xU - this.stopAnchorU[0], fix.yU - this.stopAnchorU[1]) * mU;
      if (vKmh > 7.0) {
        if (this.highVSince === null) this.highVSince = fix.tS;
        if (fix.tS - this.highVSince >= 0.8 || movedM > 8.0) {
          this.state = vKmh <= 10.0 ? 'SLOW' : 'MOVING';
          this.lowVSince = null;
          this.stopAnchorU = null;
        }
      } else {
        this.highVSince = null;
        if (movedM > 8.0) {
          this.state = 'SLOW';
          this.lowVSince = null;
          this.stopAnchorU = null;
        }
      }
    }

    // 2. Monotonic Snap-to-Route
    let rawDM = 999.0;
    let rawSProj = this.sPrevM;
    let rawTanDeg = this.measHdgDeg;
    let snappedFixOk = false;
    if (this.route !== null && fix.hAccM <= 50.0) {
      const sMin = this.snapped ? Math.max(0.0, this.sPrevM - 20.0) : 0.0;
      const sMax = this.snapped
        ? Math.min(this.route.totalM, this.sPrevM + fix.speedMps * dt + 40.0)
        : this.route.totalM;
      const cand = this.route.findSnapCandidates(fix.xU, fix.yU, sMin, sMax, vKmh >= 4.0 ? this.measHdgDeg : null);
      if (cand !== null) {
        rawDM = cand.distM;
        rawSProj = cand.sProjM;
        rawTanDeg = cand.tangentDeg;
        const dThresh = Math.max(10.0, Math.min(1.5 * fix.hAccM, 25.0));
        const hdgOk = Math.abs(angDiffDeg(this.measHdgDeg, rawTanDeg)) <= 45.0 || vKmh < 4.0;
        if (rawDM <= dThresh && hdgOk) {
          this.snapped = true;
          this.sPrevM = rawSProj;
          this.unsnapStrikes = 0;
          snappedFixOk = true;
          this.rerouteTries = 0;
        } else if (this.snapped) {
          if (rawDM > dThresh + 6.0 || !hdgOk) {
            this.unsnapStrikes += 1;
            if (this.unsnapStrikes >= 2) this.snapped = false;
          } else {
            this.unsnapStrikes = 0;
          }
        }
      }
    }

    // 3. Off-route detection, recovery & reroute retry cooldown on RAW fix
    let rerouteNow = false;
    if (this.route !== null && fix.hAccM <= 50.0) {
      if (this.offRoute) {
        if (snappedFixOk) {
          this.onRouteRecoveryStrikes += 1;
          if (this.onRouteRecoveryStrikes >= 3) {
            this.offRoute = false;
            this.offrouteDistStrikes = 0;
            this.offrouteTurnStrikes = 0;
            this.rerouteInFlight = false;
            this.onRouteRecoveryStrikes = 0;
          }
        } else {
          this.onRouteRecoveryStrikes = 0;
          if (vKmh > 5.0) {
            rerouteNow = this.tryReroute(fix.tS);
          }
        }
      } else {
        const offDThresh = Math.max(25.0, Math.min(2.0 * fix.hAccM, 50.0));
        if (rawDM > offDThresh && vKmh > 5.0) {
          this.offrouteDistStrikes += 1;
        } else {
          this.offrouteDistStrikes = 0;
        }

        const man = this.route.activeManeuver(this.sPrevM);
        const passedTurn = this.sPrevM >= man.sTurnM + 20.0 || rawDM >= 8.0;
        const hdgDiv = Math.abs(angDiffDeg(this.measHdgDeg, rawTanDeg)) > 50.0 && vKmh > 5.0;
        if (passedTurn && hdgDiv) {
          this.offrouteTurnStrikes += 1;
        } else {
          this.offrouteTurnStrikes = 0;
        }

        if (Math.abs(angDiffDeg(this.measHdgDeg, rawTanDeg)) > 120.0 && vKmh > 5.0) {
          if (this.wrongWaySinceS === null) this.wrongWaySinceS = fix.tS;
        } else {
          this.wrongWaySinceS = null;
        }
        const wrongWay = this.wrongWaySinceS !== null && fix.tS - this.wrongWaySinceS >= 4.0;

        if (this.offrouteDistStrikes >= 3 || this.offrouteTurnStrikes >= 2 || wrongWay) {
          this.offRoute = true;
          this.snapped = false;
          this.wrongWaySinceS = null;
          this.onRouteRecoveryStrikes = 0;
          rerouteNow = this.tryReroute(fix.tS);
        }
      }
    }

    // 4. Display pose & heading by state
    let outX = fix.xU;
    let outY = fix.yU;
    let outSpd = fix.speedMps;
    let hdg = this.lockedHdgDeg;
    if (this.state === 'STOPPED') {
      outSpd = 0.0;
      if (this.stopAnchorU !== null) {
        outX = this.stopAnchorU[0];
        outY = this.stopAnchorU[1];
      }
      hdg = this.lockedHdgDeg;
    } else if (this.state === 'SLOW') {
      if (this.snapped && this.route !== null) {
        const [sx, sy] = this.route.sampleAtS(this.sPrevM);
        const [, , tan] = this.route.sampleAtS(this.sPrevM + 6.0);
        outX = Math.round(sx);
        outY = Math.round(sy);
        hdg = this.filterHeading(tan, dt, 0.6);
      } else if (fix.courseDeg >= 0.0 && fix.courseAccDeg < 25.0) {
        hdg = this.filterHeading(fix.courseDeg, dt, 1.0);
      }
    } else {
      if (this.snapped && this.route !== null) {
        const lookahead = Math.max(6.0, Math.min(25.0, fix.speedMps * 0.8));
        const [sx, sy] = this.route.sampleAtS(this.sPrevM);
        const [, , tanAhead] = this.route.sampleAtS(this.sPrevM + lookahead);
        outX = Math.round(sx);
        outY = Math.round(sy);
        hdg = this.filterHeading(tanAhead, dt, 0.35);
      } else if (fix.courseDeg >= 0.0) {
        hdg = this.filterHeading(fix.courseDeg, dt, 0.35);
      } else {
        hdg = this.filterHeading(this.measHdgDeg, dt, 0.35);
      }
    }

    this.lastFix = fix;
    return {
      state: this.state,
      xU: outX,
      yU: outY,
      headingDeg: hdg,
      speedMps: outSpd,
      sM: this.snapped ? this.sPrevM : null,
      snapped: this.snapped,
      offRoute: this.offRoute,
      stopped: this.state === 'STOPPED',
      gpsOk: true,
      rerouteTriggered: rerouteNow,
    };
  }
}

export function estimateToPoseMsg(
  est: NavEstimate,
  tMs: number,
  yawDdps = 0,
  hAccM = 6,
  hasRoute = true,
  inTunnel = false,
): PoseMsg {
  let flags = 0;
  if (est.gpsOk) flags |= FLAG_GPS_OK;
  if (est.snapped) flags |= FLAG_SNAPPED;
  if (est.offRoute) flags |= FLAG_OFF_ROUTE;
  if (inTunnel) flags |= FLAG_TUNNEL;
  if (hasRoute) flags |= FLAG_HAS_ROUTE;
  if (est.stopped) flags |= FLAG_STOPPED;

  return {
    tMs: tMs & 0xffff,
    x: est.xU,
    y: est.yU,
    sDm: est.sM !== null ? Math.round(est.sM * 10.0) >>> 0 : 0xffffffff,
    headingCdeg: Math.round(wrapDeg(est.headingDeg) * 100.0) % 36000,
    speedCmps: Math.max(0, Math.min(65535, Math.round(est.speedMps * 100.0))),
    yawDdps,
    hAccM: Math.max(0, Math.min(255, Math.round(hAccM))),
    flags,
  };
}
