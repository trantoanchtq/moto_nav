#!/usr/bin/env node
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { bleInfo, destInfo, fmtDist, minutesLeft, routeProblem, stepZoom, tcpInfo } from '../src/labels.ts';
import {
  ACK_OK,
  FRAME_HDR_SIZE,
  FrameStreamDecoder,
  LANE_DIR_RIGHT,
  LANE_DIR_STRAIGHT,
  LANE_FLAG_DIVIDER,
  LANE_FLAG_UPCOMING,
  LANE_FORBID_MOTO,
  LANE_MOTO_ONLY,
  LANE_RECOMMENDED,
  MAN_ALLEY_LEFT,
  MAN_ALLEY_RIGHT,
  MAN_ARRIVE,
  MAN_LEFT,
  MAN_RIGHT,
  MAN_ROUNDABOUT,
  MAN_UTURN_RIGHT,
  MSG_POSE,
  MSG_ROUTE_CHUNK,
  MSG_TILE,
  SIGN_CAM_RED_LIGHT,
  SIGN_CAM_SPEED,
  SIGN_ENTER_KDC,
  SIGN_NO_MOTO_AHEAD,
  SIGN_LIMIT_OVERSPEED,
  SIGN_LIMIT_RESIDENTIAL,
  SIGN_LIMIT_VERIFIED,
  FLAG_GPS_OK,
  bytesToHex,
  cosLat0Q15,
  crc16Ccitt,
  decodeAck,
  decodeHello,
  decodeLaneInfo,
  decodeManeuver,
  decodePose,
  decodeRouteChunk,
  decodeStatus,
  decodeTelemetry,
  decodeTileBody,
  decodeTrafficSign,
  decodeTripClock,
  decodeViewCfg,
  encodeAck,
  encodeHello,
  encodeLaneInfo,
  encodeManeuver,
  encodePose,
  encodeRouteChunk,
  encodeStatus,
  encodeTelemetry,
  encodeTileBody,
  encodeTrafficSign,
  encodeTripClock,
  encodeViewCfg,
  frameMessage,
  hexToBytes,
  latLonToUnits,
  tileIndexOf,
  tileLocalCoord,
} from '../src/protocol_v2.ts';
import {
  HeadingSnapStateMachine,
  RouteGeometry,
  estimateToPoseMsg,
  gpsMode,
  hasArrived,
} from '../src/nav_engine.ts';
import {
  decodePolyline5,
  decodePolyline6,
  enrichVietnamInstruction,
  normalizeRoutingPrefs,
  parseGoongDirectionsResponse,
  parseGoogleMapsUrl,
  parseGoogleRoutesResponse,
  parseValhallaRouteResponse,
  providerNeedsApiKey,
  streetForDisplay,
  toRouteGeometry,
} from '../src/route_adapter.ts';
import {
  LaneDatabase,
  TrafficSignTracker,
  UserPinStore,
  isLivePackFresh,
  validateLivePack,
} from '../src/signs_lanes.ts';
import {
  classifyDestinationInput,
  encodeRouteCoordsForMap,
  parseGoongAutocompleteResponse,
  parseGoongPlaceDetailResponse,
  pushRecentDest,
  removeSavedPlace,
  selectNearbyAlertsForMap,
  upsertSavedPlace,
} from '../src/place_search.ts';
import { MotoNavSession } from '../src/transport.ts';
import { MnavNodeReader } from '../src/mnav_reader_node.ts';

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const MOBILE_DIR = path.resolve(__dirname, '..');
const MOTO_NAV_DIR = path.resolve(MOBILE_DIR, '..');
const UNIT_ONLY = process.argv.includes('--unit-only');

let checks = 0;
function check(cond, msg) {
  checks += 1;
  assert.ok(cond, msg);
}

function testGoldenParity() {
  const goldenPath = path.join(MOTO_NAV_DIR, 'tests', 'golden_packets.json');
  const golden = JSON.parse(fs.readFileSync(goldenPath, 'utf-8'));

  // Standard CRC-16/CCITT-FALSE vector
  const crcCheck = crc16Ccitt(Buffer.from('123456789', 'ascii'));
  check(crcCheck === 0x29b1, `CRC16 mismatch: 0x${crcCheck.toString(16)}`);

  // Projection & negative tile boundaries
  const [vx, vy] = latLonToUnits(golden.vn_sample.lat, golden.vn_sample.lon);
  check(vx === golden.vn_sample.x && vy === golden.vn_sample.y, 'VN unit projection mismatch');
  check(tileIndexOf(vx) === golden.vn_sample.tx && tileIndexOf(vy) === golden.vn_sample.ty, 'VN tile index mismatch');
  check(tileIndexOf(-513) === -2 && tileIndexOf(-1) === -1 && tileIndexOf(0) === 0 && tileIndexOf(512) === 1, 'tileIndexOf negatives failed');
  check(tileLocalCoord(-1, -1) === 511, 'tileLocalCoord negative failed');

  const codecs = {
    hello: [decodeHello, encodeHello],
    maneuver: [decodeManeuver, encodeManeuver],
    maneuver_mtu20: [decodeManeuver, encodeManeuver, 16],
    pose_vn: [decodePose, encodePose],
    pose_neg: [decodePose, encodePose],
    route_chunk: [decodeRouteChunk, encodeRouteChunk],
    tile_vn: [decodeTileBody, encodeTileBody],
    tile_neg: [decodeTileBody, encodeTileBody],
    trip_clock: [decodeTripClock, encodeTripClock],
    view_cfg: [decodeViewCfg, encodeViewCfg],
    traffic_sign: [decodeTrafficSign, encodeTrafficSign],
    lane_info: [decodeLaneInfo, encodeLaneInfo],
    status: [decodeStatus, encodeStatus],
    ack: [decodeAck, encodeAck],
    telemetry: [decodeTelemetry, encodeTelemetry],
  };

  for (const [name, entry] of Object.entries(codecs)) {
    const vec = golden[name];
    assert.ok(vec, `Missing golden vector ${name}`);
    const [decFn, encFn, maxFrag = 240] = entry;
    const rawFrames = hexToBytes(vec.frames_hex);

    // Byte-by-byte stream decode parity
    const dec = new FrameStreamDecoder();
    const out = [];
    for (let i = 0; i < rawFrames.length; i++) {
      out.push(...dec.feed(rawFrames.subarray(i, i + 1)));
    }
    check(out.length === 1, `${name}: expected 1 decoded message, got ${out.length}`);
    check(out[0].status === ACK_OK, `${name}: decode status != ACK_OK`);
    check(out[0].type === vec.type && out[0].seq === vec.seq, `${name}: header mismatch`);
    check(bytesToHex(out[0].body) === vec.body_hex, `${name}: body_hex mismatch on stream decode`);

    const obj = decFn(out[0].body);
    const reBody = encFn(obj);
    check(bytesToHex(reBody) === vec.body_hex, `${name}: re-encode body mismatch`);
    const reFrames = frameMessage(vec.type, vec.seq, reBody, maxFrag);
    check(bytesToHex(reFrames) === vec.frames_hex, `${name}: re-frame hex mismatch`);
  }
  console.log('[PASS] Golden packet parity (15/15 vectors C++ <-> Python <-> TS)');
}

function testNavStateMachine() {
  const [cx, cy] = latLonToUnits(10.785, 106.705);
  const cosLat = cosLat0Q15(10.785) / 32768.0;
  const route = new RouteGeometry(
    101,
    [
      [cx, cy - 300],
      [cx, cy],
      [cx, cy + 200],
      [cx + 120, cy + 200],
      [cx + 120, cy + 450],
      [cx + 360, cy + 450],
    ],
    cosLat,
    [
      { sTurnM: 280.0, type: MAN_RIGHT, exitOrMod: 0, street: 'Hẻm 285/12 CMT8' },
      { sTurnM: 520.0, type: MAN_ROUNDABOUT, exitOrMod: 2, street: 'ĐƯỜNG NGUYỄN HỮU CẢNH' },
    ],
  );

  const sm = new HeadingSnapStateMachine(route);
  // 1. Move along route -> MOVING & snapped
  let t = 0.0;
  for (let i = 0; i < 6; i++) {
    const [sx, sy, hdg] = route.sampleAtS(i * 15.0);
    const est = sm.step({
      tS: t,
      xU: Math.round(sx),
      yU: Math.round(sy),
      speedMps: 8.5,
      courseDeg: hdg,
      courseAccDeg: 8.0,
      hAccM: 6.0,
      gpsOk: true,
    });
    check(est.snapped && !est.offRoute, `Move step ${i} should snap cleanly`);
    t += 0.5;
  }

  // 2. Red-light stop with wild jittering course -> MUST lock STOPPED and not trigger off-route
  const [stopX, stopY] = route.sampleAtS(75.0);
  let lockedHdg = null;
  for (let k = 0; k < 6; k++) {
    const est = sm.step({
      tS: t,
      xU: Math.round(stopX) + (k % 2),
      yU: Math.round(stopY) - (k % 2),
      speedMps: 0.3,
      courseDeg: (k * 75) % 360,
      courseAccDeg: 45.0,
      hAccM: 9.0,
      gpsOk: true,
    });
    if (k >= 2) {
      check(est.stopped && !est.offRoute, 'Red light jitter should stay STOPPED');
      if (lockedHdg === null) lockedHdg = est.headingDeg;
      check(Math.abs(est.headingDeg - lockedHdg) < 0.01, 'STOPPED heading must stay locked');
    }
    t += 0.5;
  }

  // 3. Advance to approach turn at (cx+120, cy+450) where route turns East (90 deg),
  //    then rider misses turn and continues North (0 deg) onto parallel alley at cx+142.
  for (let s = 90.0; s <= 355.0; s += 20.0) {
    const [sx, sy, hdg] = route.sampleAtS(s);
    const est = sm.step({
      tS: t,
      xU: Math.round(sx),
      yU: Math.round(sy),
      speedMps: 6.0,
      courseDeg: hdg,
      courseAccDeg: 8.0,
      hAccM: 6.0,
      gpsOk: true,
    });
    check(!est.offRoute, `On-route step at s=${s} must not trigger offRoute`);
    t += 0.5;
  }
  let rerouteCount = 0;
  for (let k = 0; k < 6; k++) {
    const est = sm.step({
      tS: t,
      xU: cx + 142,
      yU: cy + 465 + k * 14,
      speedMps: 6.0,
      courseDeg: 0.0,
      courseAccDeg: 10.0,
      hAccM: 6.0,
      gpsOk: true,
    });
    if (est.rerouteTriggered) rerouteCount += 1;
    t += 0.5;
  }
  check(sm.offRoute, 'Parallel alley divergence must trigger offRoute');
  check(rerouteCount === 1, `Expected single reroute trigger, got ${rerouteCount}`);

  // 4. GPS loss
  const lost = sm.step({
    tS: t,
    xU: cx + 142,
    yU: cy + 520,
    speedMps: 7.0,
    courseDeg: -1,
    courseAccDeg: 99,
    hAccM: 99,
    gpsOk: false,
  });
  check(!lost.gpsOk && lost.speedMps === 0, 'GPS loss should report gpsOk=false & speed=0');
  console.log('[PASS] Section 4.3 Heading/Snap/Off-Route TS state machine');
}

function testRouteAdapter() {
  // Exact destination !3d!4d must beat viewport @lat,lng!
  const url1 =
    'https://www.google.com/maps/place/H%E1%BA%BBm+285+CMT8/@10.77000,106.67000,15z/data=!4m6!3m5!1s0x0:0x0!8m2!3d10.77981!4d106.67822!16s';
  const p1 = parseGoogleMapsUrl(url1);
  check(
    p1.kind === 'exact_pin' &&
      !p1.needsUserConfirm &&
      Math.abs(p1.lat - 10.77981) < 1e-6 &&
      Math.abs(p1.lon - 106.67822) < 1e-6,
    '!3d!4d destination pin priority failed',
  );

  // Viewport-only URL must ask confirmation
  const p2 = parseGoogleMapsUrl('https://www.google.com/maps/@21.0285,105.8542,16z');
  check(p2.kind === 'viewport_only' && p2.needsUserConfirm, 'Viewport @ fallback must require confirm');

  // Polyline5 + enrichment
  const enr1 = enrichVietnamInstruction('Vào vòng xoay đi theo lối ra thứ 2 vào Ngõ 165 Cầu Giấy');
  check(enr1.roundaboutExit === 2 && enr1.isAlley, 'Vietnam instruction enrichment failed');

  const samplePts = decodePolyline5('_p~iF~ps|U_ulLnnqC_mqNvxq`@');
  check(samplePts.length === 3 && Math.abs(samplePts[0][0] - 38.5) < 1e-4, 'Polyline5 decode failed');

  // Goong & Google fixtures
  const goongNorm = parseGoongDirectionsResponse({
    routes: [
      {
        overview_polyline: { points: '_p~iF~ps|U_ulLnnqC_mqNvxq`@' },
        legs: [
          {
            distance: { value: 1450 },
            duration: { value: 240 },
            steps: [
              { html_instructions: 'Rẽ phải vào <b>Hẻm 285 CMT8</b>', distance: { value: 450 }, maneuver: 'turn-right' },
              { html_instructions: 'Đi theo lối ra thứ 2', distance: { value: 1000 }, maneuver: 'roundabout-right' },
            ],
          },
        ],
      },
    ],
  });
  check(goongNorm.provider === 'goong' && goongNorm.alleySteps === 1 && goongNorm.roundaboutSteps === 1, 'Goong parse failed');

  const googleNorm = parseGoogleRoutesResponse({
    routes: [
      {
        distanceMeters: 1500,
        duration: '250s',
        polyline: { encodedPolyline: '_p~iF~ps|U_ulLnnqC_mqNvxq`@' },
        legs: [
          {
            steps: [
              { distanceMeters: 500, navigationInstruction: { instructions: 'Rẽ trái vào Ngõ 68 Xuân Thủy', maneuver: 'TURN_LEFT' } },
            ],
          },
        ],
      },
    ],
  });
  check(googleNorm.provider === 'google' && googleNorm.alleySteps === 1 && googleNorm.durationS === 250, 'Google parse failed');
  const geom = toRouteGeometry(9, goongNorm);
  check(
    geom.maneuvers.length === 3 &&
      geom.maneuvers[1].sTurnM === 450 &&
      geom.maneuvers[1].exitOrMod === 2 &&
      geom.maneuvers[2].type === MAN_ARRIVE,
    'toRouteGeometry start-of-step + MAN_ARRIVE mapping failed',
  );

  // Polyline6 + Valhalla OSM Hanoi fixture (roundabout type 26/27, U-turn right, alley, trailing '.')
  const p6 = decodePolyline6('gkjbg@_c`|hEv|A_X~mD_q@');
  check(
    p6.length === 3 &&
      Math.abs(p6[0][0] - 21.0265) < 1e-5 &&
      Math.abs(p6[0][1] - 105.8576) < 1e-5 &&
      Math.abs(p6[2][0] - 21.0222) < 1e-5 &&
      Math.abs(p6[2][1] - 105.8588) < 1e-5,
    'Polyline6 decode failed',
  );
  const valNorm = parseValhallaRouteResponse({
    trip: {
      summary: { length: 0.659, time: 145.4 },
      legs: [
        {
          summary: { length: 0.659, time: 145.4 },
          shape: 'gkjbg@_c`|hEv|A_X~mD_q@',
          maneuvers: [
            { type: 2, instruction: 'Lái về phía nam trên Phố Tông Đản.', length: 0.119 },
            {
              type: 26,
              instruction: 'Đi vào Quảng trường Cách mạng Tháng Tám và rẽ ra ngoài tại đoạn rẽ thứ 4 vào Phố Lê Thánh Tông.',
              roundabout_exit_count: 4,
              length: 0.07,
            },
            { type: 27, instruction: 'Rẽ ra khỏi vòng xuyến vào Phố Lê Thánh Tông.', length: 0.153 },
            { type: 12, instruction: 'Quay đầu bên phải tại Phố Lê Thánh Tông.', length: 0.12 },
            { type: 10, instruction: 'Rẽ phải vào Ngõ 3B Đặng Thái Thân.', length: 0.197 },
            { type: 4, instruction: 'Bạn đã tới nơi.', length: 0.0 },
          ],
        },
      ],
    },
  });
  check(
    valNorm.provider === 'valhalla' &&
      valNorm.distanceM === 659 &&
      valNorm.durationS === 145 &&
      valNorm.roundaboutSteps === 1 &&
      valNorm.alleySteps === 1 &&
      valNorm.steps[0].instruction === 'Lái về phía nam trên Phố Tông Đản' &&
      streetForDisplay(valNorm.steps[4].instruction) === 'Ngõ 3B Đặng Thái Thân',
    'Valhalla route parse failed',
  );
  const valGeom = toRouteGeometry(12, valNorm);
  check(
    valGeom.maneuvers.length === 6 &&
      valGeom.maneuvers[1].type === MAN_ROUNDABOUT &&
      valGeom.maneuvers[1].exitOrMod === 4 &&
      valGeom.maneuvers[3].type === MAN_UTURN_RIGHT &&
      valGeom.maneuvers[4].type === MAN_ALLEY_RIGHT &&
      valGeom.maneuvers.filter((m) => m.type === MAN_ARRIVE).length === 1,
    'Valhalla toRouteGeometry maneuver mapping failed',
  );
  check(
    !providerNeedsApiKey('valhalla') && providerNeedsApiKey('google') && providerNeedsApiKey('goong'),
    'providerNeedsApiKey mismatch',
  );
  const migratedGoong = normalizeRoutingPrefs('goong', { goong: '', google: 'gk' });
  check(
    migratedGoong.provider === 'valhalla' &&
      migratedGoong.apiKeys.valhalla === '' &&
      migratedGoong.apiKeys.google === 'gk',
    'Unconfigured goong pref must migrate to valhalla',
  );
  const keptGoong = normalizeRoutingPrefs('goong', { goong: 'mykey' });
  check(keptGoong.provider === 'goong' && keptGoong.apiKeys.goong === 'mykey', 'Configured goong must be preserved');
  const keptGoogle = normalizeRoutingPrefs('google', { google: '' });
  check(keptGoogle.provider === 'google' && keptGoogle.apiKeys.valhalla === '', 'Selected google must be preserved');
  check(
    !routeProblem(new Error('Valhalla rate limit (429)')).fix &&
      !routeProblem(new Error('Invalid Valhalla route: no motorcycle path')).fix &&
      !routeProblem(new Error('Valhalla request timed out')).fix &&
      routeProblem(new Error('Google Routes HTTP 403')).fix === 'api-key',
    'Valhalla routeProblem mapping failed',
  );
  console.log('[PASS] RouteAdapter, Valhalla OSM & Google Maps !3d!4d link parser');
}

function testOfflineDataAndTransport() {
  const mnav = new MnavNodeReader(path.join(MOTO_NAV_DIR, 'tests', 'out', 'hcmc_demo.mnav'));
  check(mnav.tileCount >= 9, `Expected >= 9 tiles in hcmc_demo.mnav, got ${mnav.tileCount}`);
  const vnTileBytes = mnav.getTile(46399, 4717);
  check(vnTileBytes !== null && vnTileBytes.length > 10, 'Failed to read HCMC tile (46399, 4717)');
  const decodedTile = decodeTileBody(vnTileBytes);
  check(decodedTile.tx === 46399 && decodedTile.ty === 4717 && decodedTile.polylines.length > 0, 'Decoded tile empty');

  // Hanoi + demo lanes
  const laneDb = new LaneDatabase();
  laneDb.loadJson(JSON.parse(fs.readFileSync(path.join(MOTO_NAV_DIR, 'data', 'hanoi_lanes.json'), 'utf-8')));
  const kiet = latLonToUnits(21.120092, 105.783004); // Võ Văn Kiệt, OSM way 1594498371
  const kietLanes = laneDb.match(kiet[0], kiet[1], 163);
  check(kietLanes !== null && kietLanes.lanes.length === 3, 'OSM-tagged lane match failed');
  check((kietLanes.lanes[0] & LANE_FORBID_MOTO) !== 0 && (kietLanes.lanes[2] & LANE_FORBID_MOTO) === 0, 'Võ Văn Kiệt: inner lane banned, outer lane allowed');
  const phong = latLonToUnits(20.976907, 105.840821); // Giải Phóng, OSM way 37371053
  check((laneDb.match(phong[0], phong[1], 181).lanes[1] & LANE_MOTO_ONLY) !== 0, 'Giải Phóng: lane 2 is motorcycle only');
  const pvd = latLonToUnits(21.055, 105.7823);
  check(laneDb.match(pvd[0], pvd[1], 8) === null, 'Phạm Văn Đồng has only template lanes: show nothing');
  check(laneDb.segments.length >= 500, `Expected >= 500 OSM-tagged lanes, got ${laneDb.segments.length}`);
  const extraSigns = JSON.parse(fs.readFileSync(path.join(MOTO_NAV_DIR, 'data', 'vn_extra_signs.json'), 'utf-8'));
  const hnAiAlerts = (extraSigns.alerts || []).filter((a) => a.source === 'osm_overpass_intersection');
  check(hnAiAlerts.length >= 35, `Expected >= 35 OSM-verified Hanoi AI camera intersections, got ${hnAiAlerts.length}`);

  // Signs binary + extra JSON
  const tracker = new TrafficSignTracker();
  tracker.loadMnsg(fs.readFileSync(path.join(MOTO_NAV_DIR, 'tests', 'out', 'signs_city.bin')));

  const [cx, cy] = latLonToUnits(10.785, 106.705);
  const route = new RouteGeometry(1, [[cx, cy - 360], [cx, cy + 200]], cosLat0Q15(10.785) / 32768.0);
  const overspeedMsg = tracker.evaluate(cx, cy - 220, 0.0, 58.0 / 3.6, route, 70.0, true);
  check(
    overspeedMsg.speedLimitKmh === 50 &&
      (overspeedMsg.limitFlags & SIGN_LIMIT_OVERSPEED) !== 0 &&
      overspeedMsg.alerts.some((a) => a.signType === SIGN_CAM_RED_LIGHT),
    'Overspeed / camera alert evaluation failed',
  );

  // Unknown road outside any zone -> speedLimitKmh === 0 (never guess!)
  const unknownMsg = tracker.evaluate(cx + 5000, cy + 5000, 0.0, 45.0 / 3.6, null, null, false);
  check(unknownMsg.speedLimitKmh === 0 && unknownMsg.alerts.length === 0, 'Unknown road must report speedLimitKmh=0');

  // 1-tap UserPinStore
  const pins = new UserPinStore();
  pins.addSignPin(SIGN_CAM_RED_LIGHT, 0, 21.055, 105.7836, 7, 'Ngã tư Cổ Nhuế');
  const pinJson = JSON.parse(pins.exportExtraSignsJson());
  check(pinJson.alerts.length === 1 && pinJson.alerts[0].sign_type === SIGN_CAM_RED_LIGHT, 'UserPinStore export failed');

  // Transport priority + pose coalescing + cache_epoch + retry
  const written = [];
  let allowWrite = false;
  const mockLink = {
    name: 'mock',
    isConnected: () => true,
    maxWriteLen: () => 244,
    canSendWriteWithoutResponse: () => allowWrite,
    write: (b) => {
      written.push(b);
      return true;
    },
  };
  let epochResets = 0;
  let retryFailed = 0;
  const sess = new MotoNavSession(mockLink, {
    onStatus: (_s, chg) => { if (chg) epochResets += 1; },
    onReliableFailed: () => { retryFailed += 1; },
  });
  sess.sendRawTile(46399, 4717, vnTileBytes, false, 100);
  sess.sendPose({ tMs: 1, x: cx, y: cy, sDm: 0, headingCdeg: 0, speedCmps: 500, yawDdps: 0, hAccM: 5, flags: 1 });
  sess.sendPose({ tMs: 2, x: cx, y: cy + 5, sDm: 10, headingCdeg: 0, speedCmps: 550, yawDdps: 0, hAccM: 5, flags: 1 });
  allowWrite = true;
  sess.flush();
  // First written frame must be coalesced POSE (0x02), followed by fragmented TILE (0x04)
  check(written[0][0] === 0x02 && written[1][0] === 0x04, 'POSE must preempt TILE and coalesce');
  const poseFramesWritten = written.filter((f) => f[0] === 0x02).length;
  check(poseFramesWritten === 1, `Expected 1 coalesced POSE frame, got ${poseFramesWritten}`);

  // Cache epoch reset clears sentTiles
  const status1 = frameMessage(0x81, 1, encodeStatus({ protoVer: 2, hw: 1, w: 240, h: 320, caps: 0, tileSlots: 9, tileSlotBytes: 4096, routeCap: 768, cacheEpoch: 0x1111 }));
  const status2 = frameMessage(0x81, 2, encodeStatus({ protoVer: 2, hw: 1, w: 240, h: 320, caps: 0, tileSlots: 9, tileSlotBytes: 4096, routeCap: 768, cacheEpoch: 0x2222 }));
  sess.onRxBytes(status1);
  sess.sendRawTile(1, 2, hexToBytes('01000000020000000000'), false, 200);
  check(sess.hasTileSent(1, 2), 'sentTiles should remember sent tile');
  sess.onRxBytes(status2);
  check(epochResets === 1 && !sess.hasTileSent(1, 2), 'New cache_epoch must invalidate sentTiles');

  // Un-ACKed retry up to 3 attempts
  sess.poll(800);
  sess.poll(1400);
  sess.poll(2000);
  sess.poll(2600);
  check(sess.retriesIssued >= 3 && retryFailed >= 1, 'Expected 3x 500ms retries then failure callback');
  console.log('[PASS] Offline .mnav/signs/lanes/pins & MotoNavSession queue/retry/epoch');
}

async function testLiveSimPcE2E() {
  const simExe = path.join(MOTO_NAV_DIR, 'build', 'sim_pc.exe');
  if (!fs.existsSync(simExe)) {
    throw new Error(`Missing sim_pc.exe at ${simExe}`);
  }
  const shotsDir = path.join(MOTO_NAV_DIR, 'tests', 'out', 'frames_ts_e2e');
  fs.rmSync(shotsDir, { recursive: true, force: true });
  fs.mkdirSync(shotsDir, { recursive: true });

  const port = 9022;
  const simProc = spawn(
    simExe,
    [
      '--headless',
      '--exit-on-disconnect',
      '--port',
      String(port),
      '--screenshot-dir',
      shotsDir,
      '--max-seconds',
      '15',
    ],
    { stdio: ['ignore', 'pipe', 'pipe'] },
  );

  let stdout = '';
  let stderr = '';
  simProc.stdout.on('data', (d) => { stdout += d.toString(); });
  simProc.stderr.on('data', (d) => { stderr += d.toString(); });

  // Wait until sim_pc binds TCP port
  const sock = await new Promise((resolve, reject) => {
    const start = Date.now();
    const tryConnect = () => {
      const s = net.createConnection({ host: '127.0.0.1', port }, () => resolve(s));
      s.on('error', () => {
        s.destroy();
        if (Date.now() - start > 4000) reject(new Error('Timed out connecting to sim_pc'));
        else setTimeout(tryConnect, 60);
      });
    };
    tryConnect();
  });

  const acks = [];
  let statusRx = null;
  const link = {
    name: 'TCP',
    isConnected: () => !sock.destroyed,
    maxWriteLen: () => 244,
    canSendWriteWithoutResponse: () => !sock.destroyed,
    write: (bytes) => sock.write(bytes),
  };
  const sess = new MotoNavSession(link, {
    onStatus: (s) => { statusRx = s; },
    onAck: (a) => { acks.push(a); },
  });
  sock.on('data', (chunk) => sess.onRxBytes(new Uint8Array(chunk)));

  const mnav = new MnavNodeReader(path.join(MOTO_NAV_DIR, 'tests', 'out', 'hcmc_demo.mnav'));
  const tracker = new TrafficSignTracker();
  tracker.loadMnsg(fs.readFileSync(path.join(MOTO_NAV_DIR, 'tests', 'out', 'signs_city.bin')));
  const [cx, cy] = latLonToUnits(10.785, 106.705);
  const cosQ15 = cosLat0Q15(10.785);
  const route = new RouteGeometry(
    201,
    [[cx, cy - 360], [cx, cy], [cx, cy + 200], [cx + 120, cy + 200], [cx + 120, cy + 450]],
    cosQ15 / 32768.0,
    [{ sTurnM: 280.0, type: MAN_RIGHT, exitOrMod: 0, street: 'ĐƯỜNG NGUYỄN HỮU CẢNH' }],
  );

  sess.sendHello({
    protoVer: 2,
    flags: 0x01,
    cosLat0Q15: cosQ15,
    phoneMonotonicMs: 1000,
    datasetVer: mnav.datasetVer,
  });
  sess.sendRouteChunk({ routeId: 201, s0Dm: 0, pts: route.ptsU });
  for (const [tx, ty] of route.tilesAlongCorridor(100, 600, 200)) {
    const rawTile = mnav.getTile(tx, ty);
    if (rawTile) sess.sendRawTile(tx, ty, rawTile);
  }
  sess.sendManeuver({
    routeId: 201,
    sTurnDm: 2800,
    type: MAN_RIGHT,
    exitOrMod: 0,
    sNextDm: 4200,
    nextType: MAN_LEFT,
    street: 'ĐƯỜNG NGUYỄN HỮU CẢNH',
  });
  sess.sendLaneInfo({
    lanes: [
      LANE_DIR_STRAIGHT | LANE_FORBID_MOTO,
      LANE_DIR_STRAIGHT | LANE_FORBID_MOTO,
      LANE_DIR_STRAIGHT | LANE_RECOMMENDED,
      LANE_DIR_STRAIGHT | LANE_DIR_RIGHT | LANE_RECOMMENDED,
    ],
    flags: LANE_FLAG_DIVIDER,
    distM: 0,
  });
  sess.sendTripClock({ remDistM: 1450, etaMin: 6, nowMin: 9 * 60 + 45, phoneBat: 86, screenMode: 1 });

  const sm = new HeadingSnapStateMachine(route);
  for (let i = 0; i < 16; i++) {
    const s = i * 16.0;
    const [sx, sy, hdg] = route.sampleAtS(s);
    const speedMps = 58.0 / 3.6;
    const est = sm.step({
      tS: i * 0.25,
      xU: Math.round(sx),
      yU: Math.round(sy),
      speedMps,
      courseDeg: hdg,
      courseAccDeg: 8.0,
      hAccM: 5.0,
      gpsOk: true,
    });
    if (i === 8) {
      sess.sendViewCfg({ zoomMode: 0, theme: 1, brightness: 100, rotation: 0 });
    }
    sess.sendPose(estimateToPoseMsg(est, i * 250, 0, 5, true, false));
    sess.sendTrafficSign(tracker.evaluate(est.xU, est.yU, est.headingDeg, speedMps, route, est.sM, est.snapped));
    await new Promise((r) => setTimeout(r, 80));
  }

  await new Promise((r) => setTimeout(r, 250));
  check(statusRx !== null && statusRx.protoVer === 2, 'Did not receive 0x81 STATUS from sim_pc.exe');
  const routeAcks = acks.filter((a) => a.type === MSG_ROUTE_CHUNK && a.status === ACK_OK);
  const tileAcks = acks.filter((a) => a.type === MSG_TILE && a.status === ACK_OK);
  check(routeAcks.length >= 1, 'Expected ACK_OK for ROUTE_CHUNK from sim_pc.exe');
  check(tileAcks.length >= 4, `Expected >= 4 ACK_OK for TILEs from sim_pc.exe, got ${tileAcks.length}`);
  check(sess.pendingCount() === 0, `Expected 0 pending un-ACKed messages, got ${sess.pendingCount()}`);

  sock.end();
  const exitCode = await new Promise((resolve) => simProc.on('close', resolve));
  check(exitCode === 0, `sim_pc.exe exited with ${exitCode}: ${stderr}`);
  check(/rx_err=0/.test(stdout) && /dropped=0/.test(stdout), `Unexpected sim_pc summary: ${stdout}`);
  const pngs = fs.readdirSync(shotsDir).filter((f) => f.endsWith('.png'));
  check(pngs.length >= 2, `Expected >= 2 PNG captures from TS E2E, got ${pngs.length}`);
  console.log(
    `[PASS] Live TypeScript -> sim_pc.exe TCP E2E (tileAcks=${tileAcks.length}, routeAcks=${routeAcks.length}, pngs=${pngs.length}, summary=${stdout.trim().split('\n').pop()})`,
  );
}

function testAuditRegressions() {
  // 1. Atomic activeMsg prevents POSE interleaving mid-TILE + handles MTU=20 for >2KB tiles
  const wireChunks = [];
  let acceptWrite = true;
  let curMtu = 20;
  const link = {
    name: 'MTU20',
    isConnected: () => true,
    maxWriteLen: () => curMtu,
    canSendWriteWithoutResponse: () => acceptWrite,
    write: (b) => {
      if (!acceptWrite) return false;
      wireChunks.push(new Uint8Array(b));
      // Simulate BLE GATT buffer full after 3 chunks of active tile
      if (wireChunks.length === 3) acceptWrite = false;
      return true;
    },
  };
  const s = new MotoNavSession(link);
  const bigTile = new Uint8Array(2400);
  bigTile.set([1, 0, 0, 0, 2, 0, 0, 0, 0, 0]);
  for (let i = 10; i < bigTile.length; i++) bigTile[i] = i & 0xff;
  s.sendRawTile(1, 2, bigTile, false, 100);
  check(wireChunks.length === 3, 'Expected write pause after 3 GATT chunks');
  // While tile paused mid-fragment, queue a POSE message -> must NOT corrupt ongoing TILE
  s.sendPose({ tMs: 5, x: 100, y: 200, sDm: 0, headingCdeg: 0, speedCmps: 400, yawDdps: 0, hAccM: 5, flags: 1 });
  acceptWrite = true;
  for (let k = 0; k < 200; k++) {
    acceptWrite = true;
    if (s.flush(200 + k) === 0) break;
  }
  const rxDec = new FrameStreamDecoder();
  const decodedMsgs = [];
  for (const ch of wireChunks) {
    for (const m of rxDec.feed(ch)) decodedMsgs.push(m);
  }
  check(
    decodedMsgs.length === 2 &&
      decodedMsgs[0].type === MSG_TILE &&
      decodedMsgs[0].status === ACK_OK &&
      decodedMsgs[0].body.length === 2400 &&
      decodedMsgs[1].type === MSG_POSE &&
      decodedMsgs[1].status === ACK_OK,
    'MTU=20 2.4KB tile + POSE must decode intact without interleaving',
  );

  // 2. MAX_IN_FLIGHT_RELIABLE=2 retries without deadlock
  let retryDrops = 0;
  const retryLink = {
    name: 'RETRY',
    isConnected: () => true,
    maxWriteLen: () => 244,
    canSendWriteWithoutResponse: () => true,
    write: () => true,
  };
  const rs = new MotoNavSession(retryLink, { onReliableFailed: () => { retryDrops += 1; } });
  rs.sendRawTile(1, 1, hexToBytes('01000000010000000000'), false, 100);
  rs.sendRawTile(1, 2, hexToBytes('01000000020000000000'), false, 100);
  rs.sendRawTile(1, 3, hexToBytes('01000000030000000000'), false, 100);
  check(rs.pendingCount() === 2, `Expected MAX_IN_FLIGHT=2, got ${rs.pendingCount()}`);
  for (let t = 700; t <= 4000; t += 600) rs.poll(t);
  check(rs.retriesIssued >= 6 && retryDrops === 3, `Expected all 3 un-ACKed tiles to retry & fail cleanly, got drops=${retryDrops}`);

  // 3. HeadingSnapStateMachine STOPPED initial anchor exit + SLOW sPrevM + offRoute recovery
  const cosQ15 = cosLat0Q15(21.05);
  const cosF = cosQ15 / 32768.0;
  const [rx0, ry0] = latLonToUnits(21.05, 105.78);
  const route = new RouteGeometry(77, [[rx0, ry0], [rx0, ry0 + 400]], cosF);
  const sm = new HeadingSnapStateMachine(route);
  const f0 = sm.step({ tS: 1, xU: rx0, yU: ry0, speedMps: 0.5, courseDeg: 0, courseAccDeg: 10, hAccM: 5, gpsOk: true });
  check(f0.state === 'STOPPED', 'Should begin STOPPED');
  // Drift >8m at low speed (< 7 km/h) -> initial stopAnchorU must let STOPPED transition to SLOW
  const f1 = sm.step({ tS: 4, xU: rx0, yU: ry0 + 22, speedMps: 1.5, courseDeg: 0, courseAccDeg: 10, hAccM: 5, gpsOk: true });
  check(f1.state === 'SLOW' && f1.snapped && Math.abs(f1.yU - (ry0 + 22)) <= 2, 'SLOW must stay at sPrevM, not jump +6m');
  // Drift off route then recover with 3 good snapped fixes
  for (let i = 0; i < 4; i++) {
    sm.step({ tS: 10 + i, xU: rx0 + 120, yU: ry0 + 40 + i * 20, speedMps: 5.0, courseDeg: 90, courseAccDeg: 10, hAccM: 5, gpsOk: true });
  }
  check(sm.offRoute, 'Expected offRoute after deviating 60m');
  for (let i = 0; i < 3; i++) {
    sm.step({ tS: 20 + i, xU: rx0, yU: ry0 + 120 + i * 10, speedMps: 5.0, courseDeg: 0, courseAccDeg: 10, hAccM: 5, gpsOk: true });
  }
  check(!sm.offRoute && sm.snapped, 'Expected auto-recovery from offRoute after 3 snapped fixes');

  // 3b. Pure-JS strict UTF-8 roundtrip & invalid sequence rejection (Hermes RN 0.76 safe)
  const encMan = encodeManeuver({ routeId: 1, sTurnDm: 100, type: MAN_RIGHT, exitOrMod: 0, sNextDm: 0, nextType: 0, street: 'Phố Huế 🛵' });
  const decMan = decodeManeuver(encMan);
  check(decMan.street === 'Phố Huế 🛵', 'Pure-JS UTF-8 BMP+surrogate roundtrip failed');
  const badUtf8 = new Uint8Array(encMan);
  badUtf8[badUtf8.length - 1] = 0xff;
  let utf8Rejected = false;
  try { decodeManeuver(badUtf8); } catch { utf8Rejected = true; }
  check(utf8Rejected, 'Pure-JS strict UTF-8 decoder must reject invalid sequence');

  // 4. LaneDatabase warnAheadM=100 at 60m ahead
  const laneDb = new LaneDatabase();
  laneDb.loadJson(JSON.parse(fs.readFileSync(path.join(MOTO_NAV_DIR, 'data', 'hanoi_lanes.json'), 'utf-8')));
  const seg0 = laneDb.segments[0];
  const vx = seg0.bx - seg0.ax;
  const vy = seg0.by - seg0.ay;
  const sLen = Math.hypot(vx, vy);
  const backU = 60.0 / seg0.mPerUnit;
  const qx = Math.round(seg0.ax - backU * (vx / sLen));
  const qy = Math.round(seg0.ay - backU * (vy / sLen));
  const upLane = laneDb.match(qx, qy, seg0.headingDeg);
  check(upLane !== null && (upLane.flags & LANE_FLAG_UPCOMING) !== 0 && upLane.distM >= 50 && upLane.distM <= 70, 'LaneDatabase upcoming 60m match failed');

  // 5. Real Hanoi 53k-zone spatial index performance benchmark
  const hanoiSignsPath = path.join(MOBILE_DIR, 'modules', 'motonav-native', 'ios', 'Resources', 'hanoi_signs.bin');
  if (fs.existsSync(hanoiSignsPath)) {
    const tracker = new TrafficSignTracker();
    tracker.loadMnsg(fs.readFileSync(hanoiSignsPath));
    const t0 = performance.now();
    for (let i = 0; i < 200; i++) {
      const [px, py] = latLonToUnits(21.0285 + (i % 20) * 0.001, 105.8542 + (i % 10) * 0.001);
      tracker.evaluate(px, py, 10, 12.0, null, null, false);
    }
    const dt = performance.now() - t0;
    check(tracker.speedZones.length > 40000 && dt < 50.0, `Expected 200 evals on 53k zones < 50ms, took ${dt.toFixed(1)}ms`);
    console.log(`[PASS] Audit regressions + 53k Hanoi zone spatial evals (${tracker.speedZones.length} zones, 200 evals in ${dt.toFixed(1)}ms)`);
  } else {
    console.log('[PASS] Audit regressions (unit checks)');
  }
}

async function testRealHanoiSimPcE2E() {
  const hanoiMnav = path.join(MOBILE_DIR, 'modules', 'motonav-native', 'ios', 'Resources', 'hanoi.mnav');
  const hanoiSigns = path.join(MOBILE_DIR, 'modules', 'motonav-native', 'ios', 'Resources', 'hanoi_signs.bin');
  const simExe = path.join(MOTO_NAV_DIR, 'build', 'sim_pc.exe');
  if (!fs.existsSync(hanoiMnav) || !fs.existsSync(simExe)) {
    console.log('[SKIP] hanoi.mnav or sim_pc.exe not found');
    return;
  }

  const shotsDir = path.join(MOTO_NAV_DIR, 'tests', 'out', 'frames_hanoi_real');
  fs.rmSync(shotsDir, { recursive: true, force: true });
  fs.mkdirSync(shotsDir, { recursive: true });

  const port = 9023;
  const simProc = spawn(
    simExe,
    ['--headless', '--exit-on-disconnect', '--port', String(port), '--screenshot-dir', shotsDir, '--max-seconds', '15'],
    { stdio: ['ignore', 'pipe', 'pipe'] },
  );
  let stdout = '';
  simProc.stdout.on('data', (d) => { stdout += d.toString(); });

  const sock = await new Promise((resolve, reject) => {
    const start = Date.now();
    const tryConn = () => {
      const s = net.createConnection({ host: '127.0.0.1', port }, () => resolve(s));
      s.on('error', () => {
        s.destroy();
        if (Date.now() - start > 4000) reject(new Error('Timed out connecting to sim_pc (9023)'));
        else setTimeout(tryConn, 60);
      });
    };
    tryConn();
  });

  const acks = [];
  const sess = new MotoNavSession(
    {
      name: 'TCP_HN',
      isConnected: () => !sock.destroyed,
      maxWriteLen: () => 244,
      canSendWriteWithoutResponse: () => !sock.destroyed,
      write: (bytes) => sock.write(bytes),
    },
    { onAck: (a) => acks.push(a) },
  );
  sock.on('data', (chunk) => sess.onRxBytes(new Uint8Array(chunk)));

  const reader = new MnavNodeReader(hanoiMnav);
  const tracker = new TrafficSignTracker();
  if (fs.existsSync(hanoiSigns)) tracker.loadMnsg(fs.readFileSync(hanoiSigns));
  const laneDb = new LaneDatabase();
  laneDb.loadJson(JSON.parse(fs.readFileSync(path.join(MOTO_NAV_DIR, 'data', 'hanoi_lanes.json'), 'utf-8')));

  const pvdChain = [
    [21.04624, 105.78145], [21.04690, 105.78149], [21.04745, 105.78154],
    [21.04872, 105.78164], [21.04932, 105.78168], [21.05473, 105.78225],
    [21.05871, 105.78322], [21.05895, 105.78322], [21.06019, 105.78355],
    [21.06434, 105.78463], [21.06661, 105.78516], [21.06768, 105.78537],
    [21.06831, 105.78545], [21.06848, 105.78546], [21.06905, 105.78549],
    [21.06951, 105.78550], [21.07521, 105.78598], [21.07665, 105.78647],
    [21.07913, 105.78812], [21.07996, 105.78845],
  ];
  const ptsU = pvdChain.map(([la, lo]) => latLonToUnits(la, lo));
  const cosQ15 = cosLat0Q15(21.06);
  const route = new RouteGeometry(
    301,
    ptsU,
    cosQ15 / 32768.0,
    [{ sTurnM: 3650.0, type: MAN_RIGHT, exitOrMod: 0, street: 'CẦU THĂNG LONG' }],
  );

  sess.sendHello({ protoVer: 2, flags: 0x01, cosLat0Q15: cosQ15, phoneMonotonicMs: 1000, datasetVer: reader.datasetVer });
  sess.sendTripClock({ remDistM: 3800, etaMin: 6, nowMin: 17 * 60 + 30, phoneBat: 92, screenMode: 1 });
  sess.sendRouteChunk({ routeId: 301, s0Dm: 0, pts: route.ptsU });
  sess.sendManeuver({ routeId: 301, sTurnDm: 36500, type: MAN_RIGHT, exitOrMod: 0, sNextDm: 0, nextType: 0, street: 'CẦU THĂNG LONG' });

  const sm = new HeadingSnapStateMachine(route);
  const offsets = [[0, 0], [0, 1], [0, -1], [-1, 0], [1, 0], [-1, 1], [1, 1], [-1, -1], [1, -1]];
  // Traverse ~2.2 km across >8 tile rows using strict 3x3 window pruning to prove zero 10s black void
  for (let step = 0; step < 30; step++) {
    const curS = Math.min(route.totalM - 50, step * 75.0);
    const [sx, sy, hdg] = route.sampleAtS(curS);
    const est = sm.step({
      tS: step * 5.4,
      xU: Math.round(sx),
      yU: Math.round(sy),
      speedMps: 50 / 3.6,
      courseDeg: hdg,
      courseAccDeg: 5.0,
      hAccM: 5.0,
      gpsOk: true,
    });
    check(est.snapped && !est.offRoute, `Real PVD step ${step} lost snap or went off-route`);
    if (step === 15) sess.sendViewCfg({ zoomMode: 0, theme: 1, brightness: 100, rotation: 0 });
    sess.sendPose(estimateToPoseMsg(est, step * 500, 0, 5, true, false));
    const txc = tileIndexOf(est.xU);
    const tyc = tileIndexOf(est.yU);
    sess.pruneSentTilesOutside(txc, tyc, 1);
    for (const [dx, dy] of offsets) {
      if (!sess.hasTileSent(txc + dx, tyc + dy)) {
        const raw = reader.getTile(txc + dx, tyc + dy);
        if (raw) sess.sendRawTile(txc + dx, tyc + dy, raw, false, step * 500);
      }
    }
    const ln = laneDb.match(est.xU, est.yU, est.headingDeg);
    if (ln) sess.sendLaneInfo(ln);
    sess.sendTrafficSign(tracker.evaluate(est.xU, est.yU, est.headingDeg, est.speedMps, route, est.sM, est.snapped));
    await new Promise((r) => setTimeout(r, 60));
  }

  await new Promise((r) => setTimeout(r, 250));
  const tileAcks = acks.filter((a) => a.type === MSG_TILE && a.status === ACK_OK).length;
  check(tileAcks >= 18, `Expected >= 18 real Hanoi tile ACKs across 2.2 km, got ${tileAcks}`);
  sock.end();
  const exitCode = await new Promise((resolve) => simProc.on('close', resolve));
  check(exitCode === 0, `sim_pc.exe (Hanoi E2E) exited ${exitCode}`);
  check(/rx_err=0/.test(stdout) && /dropped=0/.test(stdout), `Hanoi E2E summary error: ${stdout}`);
  const pngs = fs.readdirSync(shotsDir).filter((f) => f.endsWith('.png'));
  check(pngs.length >= 2, `Expected >= 2 real Hanoi PNGs, got ${pngs.length}`);
  console.log(`[PASS] Real Hanoi .mnav E2E 2.2km (tileAcks=${tileAcks}, pngs=${pngs.length})`);
}

function testRideFixes() {
  // Routes past ~15 km used to throw in encodeRouteChunk, so the display never got the line
  const coords = [];
  for (let i = 0; i <= 250; i++) coords.push([21.0 + i * 0.0009, 105.8]);
  const longRoute = toRouteGeometry(5, {
    provider: 'goong', distanceM: 25000, durationS: 1800, coords, alleySteps: 0, roundaboutSteps: 0,
    steps: [
      { instruction: 'Đi thẳng', distanceM: 12000, maneuver: 'straight', roundaboutExit: 0, isAlley: false },
      { instruction: 'Rẽ phải', distanceM: 13000, maneuver: 'turn-right', roundaboutExit: 0, isAlley: false },
    ],
  });
  let win = longRoute.routeWindow(0);
  let sends = 1;
  for (let sCur = 0; sCur <= longRoute.totalM; sCur += 20) {
    if (longRoute.isWindowStale(win, sCur)) {
      win = longRoute.routeWindow(sCur);
      sends += 1;
    }
    encodeRouteChunk({ routeId: 5, s0Dm: Math.round(longRoute.sM[win[0]] * 10), pts: longRoute.ptsU.slice(...win) });
    if (longRoute.sM[win[0]] > sCur || longRoute.sM[win[1] - 1] < sCur - 1) throw new Error(`Rider left window at ${sCur}`);
  }
  check(win[1] === longRoute.ptsU.length && sends <= 5, `Long route must reach the end in few sends, got ${sends}`);

  // A late retry must not put the previous route back on the display
  const out = [];
  const sess = new MotoNavSession({
    name: 'mock', isConnected: () => true, maxWriteLen: () => 244, canSendWriteWithoutResponse: () => true,
    write: (b) => { out.push(b); return true; },
  });
  const t0 = 2_000_000_000_000;
  sess.sendRouteChunk({ routeId: 1, s0Dm: 0, pts: [[0, 0], [5, 5]] }, t0);
  sess.sendRouteChunk({ routeId: 2, s0Dm: 0, pts: [[0, 0], [9, 9]] }, t0);
  out.length = 0;
  sess.poll(t0 + 600);
  const dec = new FrameStreamDecoder();
  const resent = out.flatMap((b) => dec.feed(b)).filter((m) => m.type === MSG_ROUTE_CHUNK).map((m) => decodeRouteChunk(m.body).routeId);
  check(resent.join() === '2', `Only the newest route may be retried, got ${resent.join()}`);

  // Ending a ride: no route on the machine, and the 1-point "clear" chunk is encodable
  const machine = new HeadingSnapStateMachine(longRoute);
  machine.setRoute(null);
  check(machine.route === null && encodeRouteChunk({ routeId: 3, s0Dm: 0, pts: [[0, 0]] }).length === 16, 'Route clear failed');

  // Text copied from the Google Maps share sheet, bare coordinates, broken escapes
  const shared = parseGoogleMapsUrl('Văn Miếu\nhttps://www.google.com/maps/place/V%C4%83n+Mi%E1%BA%BFu/data=!3d21.02!4d105.83');
  check(shared.kind === 'exact_pin' && shared.addressQuery === 'Văn Miếu', 'Share-sheet text must be understood');
  check(parseGoogleMapsUrl('21.0285, 105.8542').lat === 21.0285, 'Bare coordinates must be understood');
  check(parseGoogleMapsUrl('105.8542, 21.0285').kind === 'unknown', 'Swapped coordinates must be refused');
  check(parseGoogleMapsUrl('https://www.google.com/maps/place/%E0%A4%A/').kind === 'address_only', 'Bad escape must not throw');

  // Undo of a mistaken pin stops its alert
  const tracker = new TrafficSignTracker();
  tracker.loadExtraJson({ alerts: [{ lat: 21.03, lon: 105.85, sign_type: SIGN_CAM_RED_LIGHT, value: 0, heading_deg: 0 }] });
  const [px, py] = latLonToUnits(21.03, 105.85);
  const alertsNear = () => tracker.evaluate(px, py - 200, 0, 8, null, null, false).alerts.length;
  check(alertsNear() === 1, 'Pinned camera must alert');
  tracker.removeAlert(SIGN_CAM_RED_LIGHT, px, py);
  check(alertsNear() === 0, 'Undone pin must not alert');

  // Words on screen
  check(bleInfo('4').link !== 'on' && bleInfo('connected').link === 'on', 'Bluetooth off must not read as connected');
  check(
    tcpInfo('waiting(POSIXErrorCode(rawValue: 37): Operation already in progress)', 'pc').link === 'connecting' &&
      tcpInfo('ready', 'pc').link === 'on',
    '"already" in an error is not "ready"',
  );
  check(
    [4, 96, 994, 996, 4230, 9960, 25066].map(fmtDist).join('|') === '4 m|96 m|990 m|1,0 km|4,2 km|10 km|25 km',
    'fmtDist',
  );
  check(minutesLeft(480, 2000, 1000) === 4 && minutesLeft(0, 2000, 1000) === 0, 'minutesLeft');
  check(stepZoom(0, 'in') === 2 && stepZoom(0, 'out') === 4 && stepZoom(1, 'in') === 1 && stepZoom(6, 'out') === 6, 'stepZoom');
  check(destInfo(parseGoogleMapsUrl('https://www.google.com/maps/@21.0285,105.8542,16z')).warn === true, 'Viewport needs a warning');
  check(destInfo(parseGoogleMapsUrl('https://www.google.com/maps/place/Ho+Tay/')).usable === false, 'Address-only is not routable');
  check(routeProblem(new Error('Goong HTTP 403')).fix === 'api-key' && !routeProblem(new Error('NO_GPS')).fix, 'routeProblem');

  // LANE_MOTO_ONLY parity + clear() + validateLivePack
  check(LANE_MOTO_ONLY === 0x80, 'LANE_MOTO_ONLY must be 0x80');
  const livePack = validateLivePack({
    schema_version: 1,
    updated_at: '2026-12-23T08:00:00Z',
    lanes: {
      segments: [{
        id: 't_moto_only', start_lat: 21.05, start_lon: 105.782, end_lat: 21.052, end_lon: 105.782,
        heading_deg: 0, heading_tol_deg: 40, radius_m: 25, warn_ahead_m: 100, has_divider: true,
        lanes: [{ dirs: ['straight'], moto: false }, { dirs: ['straight'], moto: true, moto_only: true, recommended: true }],
      }],
    },
    signs: { speed_zones: [], alerts: [{ lat: 21.051, lon: 105.782, sign_type: SIGN_CAM_RED_LIGHT, value: 0, heading_deg: 65535 }] },
  });
  check(livePack.laneCount === 1 && livePack.alertCount === 1, 'validateLivePack counts');
  let badPackFailed = false;
  try { validateLivePack({ lanes: {}, signs: { alerts: [] } }); } catch { badPackFailed = true; }
  check(badPackFailed, 'validateLivePack must reject missing lanes.segments');

  const hotDb = new LaneDatabase();
  hotDb.loadJson(livePack.lanes);
  const [mx, my] = latLonToUnits(21.051, 105.782);
  const matched = hotDb.match(mx, my, 0);
  check(matched !== null && (matched.lanes[1] & LANE_MOTO_ONLY) !== 0, 'LANE_MOTO_ONLY match');
  hotDb.clear();
  check(hotDb.segments.length === 0 && hotDb.match(mx, my, 0) === null, 'LaneDatabase.clear');

  const hotSigns = new TrafficSignTracker();
  hotSigns.loadExtraJson(livePack.signs);
  check(hotSigns.alerts.length === 1, 'hotSigns loaded');
  hotSigns.clear();
  check(hotSigns.alerts.length === 0 && hotSigns.speedZones.length === 0, 'TrafficSignTracker.clear');

  console.log('[PASS] Ride fixes: long routes, stale retries, ending a ride, link text, pin undo, status words');
}

function testAuditFixes() {
  const cos = cosLat0Q15(21.03) / 32768.0;
  const [x0, y0] = latLonToUnits(21.03, 105.8);
  const pt = (east, north) => [Math.round(x0 + east / (0.5 * cos)), Math.round(y0 + north / (0.5 * cos))];
  const fix = (tS, east, north, courseDeg) => {
    const [xU, yU] = pt(east, north);
    return { tS, xU, yU, speedMps: 10, courseDeg, courseAccDeg: 5, hAccM: 6, gpsOk: true };
  };
  const right = (sTurnM) => ({ sTurnM, type: MAN_RIGHT, exitOrMod: 0, street: 'x' });

  // F1a: riding backwards along the route must be reported, without hammering the routing API
  const straight = new RouteGeometry(1, [pt(0, 0), pt(0, 2000)], cos, [right(1500)]);
  const back = new HeadingSnapStateMachine(straight);
  let firstOff = null;
  const reroutes = [];
  for (let t = 0; t < 60; t++) {
    const est = back.step(fix(t, 0, 1000 - 10 * t, 180));
    if (est.offRoute && firstOff === null) firstOff = t;
    if (est.rerouteTriggered) {
      reroutes.push(t);
      back.markRerouteFailed();
    }
  }
  check(firstOff !== null && firstOff <= 5, `Wrong way must be off-route within 5 s, got ${firstOff}`);
  check(reroutes.join() === '4,14,34', `Reroute waits must grow 10, 20, 40 s, got ${reroutes.join()}`);

  // F1b: out 400 m and back on the same centreline must stay on the route
  const uturn = new HeadingSnapStateMachine(new RouteGeometry(2, [pt(0, 0), pt(0, 400), pt(0, -400)], cos, [right(400), right(700)]));
  for (let t = 0; t < 40; t++) uturn.step(fix(t, 0, 10 * t, 0));
  let lastS = 0;
  for (let k = 1; k < 60; k++) {
    const est = uturn.step(fix(40 + k, 0, 400 - 10 * k, 180));
    check(est.snapped && !est.offRoute, `Return leg must stay snapped at ${k} s`);
    lastS = est.sM;
  }
  check(Math.abs(lastS - 990) <= 5, `Progress after the U-turn must be ~990 m, got ${lastS}`);

  // F1c: a normal 90 degree corner with a course that lags 2 s is not an alarm
  const corner = new HeadingSnapStateMachine(new RouteGeometry(3, [pt(0, 0), pt(0, 300), pt(300, 300)], cos, [right(300)]));
  for (let t = 0; t < 60; t++) {
    const s = 10 * t;
    const est = corner.step(s <= 300 ? fix(t, 0, s, 0) : fix(t, s - 300, 300, s <= 320 ? 0 : 90));
    check(!est.offRoute, `Corner must not be off-route at ${t} s`);
  }

  // F1d: one wrong-way fix before a tunnel and one after it are not 4 seconds of wrong way
  const tunnel = new HeadingSnapStateMachine(straight);
  tunnel.step(fix(0, 0, 1000, 180));
  tunnel.step({ ...fix(1, 0, 990, 180), gpsOk: false });
  check(!tunnel.step(fix(60, 0, 980, 180)).offRoute, 'Wrong-way timer must restart after GPS loss');

  // F2: street name survives long instructions
  const street = (instruction) =>
    decodeManeuver(encodeManeuver({ routeId: 1, sTurnDm: 0, type: MAN_RIGHT, exitOrMod: 0, sNextDm: 0, nextType: 0, street: streetForDisplay(instruction) })).street;
  check(street('Tại vòng xuyến, đi theo lối ra thứ 2 vào Đường Nguyễn Văn Huyên') === 'Đường Nguyễn Văn Huyên', 'Roundabout street');
  check(street('Đi vào vòng xuyến rồi đi theo lối ra thứ 3 vào Phố Trần Duy Hưng') === 'Phố Trần Duy Hưng', 'Last " vào " wins');
  check(street('Rẽ phải vào Phố Huế\nĐiểm đến ở bên phải') === 'Phố Huế', 'Only the first line counts');
  check(street('Đi thẳng') === 'Đi thẳng', 'No street name keeps the instruction');
  check(street('Rẽ trái vào Phố Huế'.normalize('NFD')) === 'Phố Huế', 'Decomposed Vietnamese must work');

  // F3: one real camera is one alert
  const cam = (lat, heading_deg) => ({ lat, lon: 105.85, sign_type: SIGN_CAM_RED_LIGHT, value: 0, heading_deg });
  const tracker = new TrafficSignTracker();
  tracker.loadExtraJson({ alerts: [cam(21.03, 0), cam(21.0301, 0), cam(21.0301, 180), cam(21.031, 0)] });
  check(tracker.alerts.length === 3, `11 m apart, same direction = duplicate; got ${tracker.alerts.length}`);
  // F4: distance without a route uses the real latitude
  const [ax, ay] = latLonToUnits(21.03 - 200 / 111320, 105.85);
  const near = tracker.evaluate(ax, ay, 0, 8, null, null, false).alerts[0].distM;
  check(Math.abs(near - 200) <= 2, `200 m must read 200 m, got ${near}`);
  // F3b: a pin next to a known camera adds nothing, and undoing it leaves the camera alone
  const pinned = new TrafficSignTracker();
  pinned.loadExtraJson({ alerts: [cam(21.03, 65535)] });
  pinned.loadExtraJson({ alerts: [cam(21.0301, 90)] });
  check(pinned.alerts.length === 1, 'A pin next to a known camera is a duplicate');
  const [px, py] = latLonToUnits(21.0301, 105.85);
  pinned.removeAlert(SIGN_CAM_RED_LIGHT, px, py);
  check(pinned.evaluate(ax, ay, 0, 8, null, null, false).alerts.length === 1, 'Undoing the pin keeps the camera');

  // F5: old downloads never override newer bundled data
  check(isLivePackFresh('2026-12-23T08:00:00+00:00', '2026-12-23T08:00:00+00:00'), 'Same age is fine');
  check(!isLivePackFresh('2026-12-20T08:00:00Z', '2026-12-23T08:00:00+00:00') && !isLivePackFresh('', '2026-12-23T08:00:00+00:00'), 'Old or undated pack must be ignored');
  const bundled = JSON.parse(fs.readFileSync(path.join(MOBILE_DIR, 'src', 'data', 'hanoi_lanes.json'), 'utf-8'));
  check(Number.isFinite(Date.parse(bundled.updated_at)), 'Bundled lanes must carry updated_at');
  check(bundled.segments.every((s) => s.source !== 'hanoi_corridor_osm_snapped'), 'Template lanes must not ship');

  // F6: no leg may be longer than the renderer can project
  const long = new RouteGeometry(4, [pt(0, 0), pt(1000, 2800), pt(1010, 2810)], cos, [right(100)]);
  const legs = long.sM.slice(1).map((s, i) => s - long.sM[i]);
  check(Math.max(...legs) <= 251, `Longest leg ${Math.max(...legs)} m`);
  check(Math.abs(long.totalM - Math.hypot(1000, 2800) - Math.hypot(10, 10)) < 2, `Length must not change, got ${long.totalM}`);

  // F7: GPS power and end of ride
  const mode = (patch) => gpsMode({ wantLink: true, linkOn: false, lostForMs: 0, hasRealRoute: false, waiting: false, ...patch });
  check(mode({ linkOn: true, lostForMs: 9e9 }) === 'full' && mode({ lostForMs: 119_999 }) === 'full', 'Linked or just lost: full GPS');
  check(mode({ lostForMs: 120_000 }) === 'standby', 'Bike switched off for 2 minutes: standby');
  check(mode({ lostForMs: 9e9, hasRealRoute: true }) === 'full' && mode({ lostForMs: 9e9, waiting: true }) === 'full', 'Route or position request: full GPS');
  check(mode({ wantLink: false }) === 'off', 'Nothing needs GPS: off');
  const at = (patch) => ({ gpsOk: true, stopped: false, offRoute: false, ...patch });
  check(hasArrived(at({ stopped: true }), 975, 1000) && hasArrived(at({ offRoute: true }), 990, 1000), 'Stopped at or ridden past the destination');
  check(!hasArrived(at({}), 990, 1000) && !hasArrived(at({ stopped: true }), 900, 1000), 'Still riding, or stopped too early');
  check(!hasArrived(at({ gpsOk: false, stopped: true }), 990, 1000), 'No GPS never means arrived');

  // Subsequent tasks insert tests right above this line
  console.log('[PASS] Audit fixes');
}

function testPlaceSearchAndMapHelpers() {
  check(classifyDestinationInput('') === 'empty', 'Empty input');
  check(classifyDestinationInput('https://maps.app.goo.gl/abc') === 'link_or_coords', 'Maps URL');
  check(classifyDestinationInput('21.0285, 105.8542') === 'link_or_coords', 'Bare coords');
  check(classifyDestinationInput('Hồ Hoàn Kiếm') === 'search_query', 'Vietnamese place query');

  const ac = parseGoongAutocompleteResponse({
    predictions: [{
      place_id: 'pid_1',
      description: 'Hồ Hoàn Kiếm, Hoàn Kiếm, Hà Nội',
      structured_formatting: { main_text: 'Hồ Hoàn Kiếm', secondary_text: 'Hoàn Kiếm, Hà Nội' },
    }],
  });
  check(ac.length === 1 && ac[0].placeId === 'pid_1' && ac[0].title === 'Hồ Hoàn Kiếm', 'Goong autocomplete');

  const det = parseGoongPlaceDetailResponse({
    result: { name: 'Văn Miếu', formatted_address: '58 Quốc Tử Giám', geometry: { location: { lat: 21.0277, lng: 105.8355 } } },
  });
  check(det !== null && Math.abs(det.lat - 21.0277) < 1e-4, 'Goong place detail');
  check(parseGoongPlaceDetailResponse({ result: {} }) === null, 'Invalid place detail rejected');

  let saved = upsertSavedPlace([], { name: 'Nhà', lat: 21.03, lon: 105.8 });
  saved = upsertSavedPlace(saved, { name: 'Nhà mới', lat: 21.0301, lon: 105.8 }); // < 30 m -> update in place
  check(saved.length === 1 && saved[0].name === 'Nhà mới', 'upsertSavedPlace updates nearby entry');
  saved = upsertSavedPlace(saved, { name: 'Cơ quan', lat: 21.05, lon: 105.82 });
  check(saved.length === 2, 'upsertSavedPlace adds distinct entry');
  check(upsertSavedPlace(saved, { name: 'Cơ quan', lat: 21.07, lon: 105.84 }).length === 3, 'Two places may share a name');
  let many = [];
  for (let i = 0; i < 20; i++) many = upsertSavedPlace(many, { name: `P${i}`, lat: 21 + i * 0.01, lon: 105.8 });
  check(many.length === 20, 'Saving a new place never drops an old one');
  saved = removeSavedPlace(saved, saved[0].id);
  check(saved.length === 1, 'removeSavedPlace removes by id');

  let rec = pushRecentDest([], { name: 'A', lat: 21.02, lon: 105.81 });
  rec = pushRecentDest(rec, { name: 'B', lat: 21.05, lon: 105.82 });
  rec = pushRecentDest(rec, { name: 'A2', lat: 21.0201, lon: 105.81 }); // < 40 m -> moves to front
  check(rec.length === 2 && rec[0].name === 'A2', 'pushRecentDest dedups and promotes');

  const longCoords = Array.from({ length: 1000 }, (_, i) => [21.0 + i * 0.0001, 105.8]);
  const enc = JSON.parse(encodeRouteCoordsForMap(longCoords, 100));
  check(enc.length === 100 && enc[0][0] === 21.0 && Math.abs(enc[99][0] - 21.0999) < 1e-4, 'encodeRouteCoordsForMap preserves ends');

  const [ax, ay] = latLonToUnits(21.03, 105.85);
  const [fx, fy] = latLonToUnits(21.15, 105.85);
  const alertsJson = JSON.parse(selectNearbyAlertsForMap([
    { x: ax, y: ay, signType: SIGN_CAM_RED_LIGHT, value: 0, headingDeg: 65535 },
    { x: ax + 100, y: ay, signType: SIGN_NO_MOTO_AHEAD, value: 0, headingDeg: 65535 },
    { x: ax + 20, y: ay, signType: SIGN_ENTER_KDC, value: 50, headingDeg: 65535 }, // excluded
    { x: fx, y: fy, signType: SIGN_CAM_SPEED, value: 60, headingDeg: 65535 }, // > 3 km excluded
  ], 21.03, 105.85, 3000, 50));
  check(alertsJson.length === 2 && alertsJson[0].type === SIGN_CAM_RED_LIGHT && alertsJson[1].type === SIGN_NO_MOTO_AHEAD, 'selectNearbyAlertsForMap filters and sorts');
  console.log('[PASS] Place search, saved/recent destinations & MapKit serializers');
}

async function main() {
  testGoldenParity();
  testNavStateMachine();
  testRouteAdapter();
  testOfflineDataAndTransport();
  testAuditRegressions();
  testRideFixes();
  testAuditFixes();
  testPlaceSearchAndMapHelpers();
  if (!UNIT_ONLY) {
    await testLiveSimPcE2E();
    await testRealHanoiSimPcE2E();
  }
  console.log(`ALL MOBILE_APP CHECKS PASSED (${checks} assertions)`);
}

main().catch((err) => {
  console.error('TEST FAILED:', err);
  process.exit(1);
});
