import React, { useEffect, useRef, useState } from 'react';
import {
  AppState,
  Pressable,
  SafeAreaView,
  ScrollView,
  StyleSheet,
  Text,
  TextInput,
  View,
} from 'react-native';
import { StatusBar } from 'expo-status-bar';

import hanoiLanesJson from './src/data/hanoi_lanes.json';
import vnExtraSignsJson from './src/data/vn_extra_signs.json';
import {
  HeadingSnapStateMachine,
  RouteGeometry,
  estimateToPoseMsg,
  headingOfVec,
} from './src/nav_engine.ts';
import {
  base64ToBytes,
  bytesToBase64,
  loadNativeModule,
  type ActivityMode,
  type NativeLocationFix,
} from './src/native_bridge.ts';
import {
  MAN_RIGHT,
  SIGN_CAM_RED_LIGHT,
  SIGN_CAM_SPEED,
  cosLat0Q15,
  latLonToUnits,
  tileIndexOf,
} from './src/protocol_v2.ts';
import {
  fetchGoongRoute,
  fetchGoogleRoute,
  resolveGoogleMapsLink,
  toRouteGeometry,
  type ParsedGoogleMapsLink,
  type RoutingProvider,
} from './src/route_adapter.ts';
import { LaneDatabase, TrafficSignTracker, UserPinStore } from './src/signs_lanes.ts';
import { MotoNavSession, type TransportLink } from './src/transport.ts';

type LinkKind = 'ble' | 'tcp';

export default function App() {
  const native = useRef(loadNativeModule()).current;
  const navMachine = useRef(new HeadingSnapStateMachine()).current;
  const laneDb = useRef(new LaneDatabase()).current;
  const signTracker = useRef(new TrafficSignTracker()).current;
  const pinStore = useRef(new UserPinStore()).current;

  const [inForeground, setInForeground] = useState(AppState.currentState === 'active');
  const [linkKind, setLinkKind] = useState<LinkKind>('tcp');
  const [tcpHost, setTcpHost] = useState('192.168.100.51');
  const [tcpPort, setTcpPort] = useState('9021');
  const [connected, setConnected] = useState(false);

  const [provider, setProvider] = useState<RoutingProvider>('goong');
  const [activityMode, setActivityMode] = useState<ActivityMode>('otherNavigation');
  const [apiKey, setApiKey] = useState('');
  const [mapsLink, setMapsLink] = useState('');
  const [parsedDest, setParsedDest] = useState<ParsedGoogleMapsLink | null>(null);

  const [theme, setTheme] = useState<0 | 1>(0);
  const [zoomMode, setZoomMode] = useState<number>(0);
  const [northUp, setNorthUp] = useState<number>(0);

  const [demoRunning, setDemoRunning] = useState(false);
  const [mapSummary, setMapSummary] = useState('Chưa nạp .mnav');
  const [tilesSentCount, setTilesSentCount] = useState(0);
  const [lastFix, setLastFix] = useState<NativeLocationFix | null>(null);
  const [maxPoseGapMs, setMaxPoseGapMs] = useState(0);
  const [pinCount, setPinCount] = useState(0);
  const [statusLog, setStatusLog] = useState('Sẵn sàng (Native: ' + (native ? 'OK' : 'JS-only') + ')');

  // Mutable refs keep MotoNavSession singleton alive across connection/UI transitions
  const linkKindRef = useRef<LinkKind>(linkKind);
  const connectedRef = useRef<boolean>(connected);
  const themeRef = useRef<0 | 1>(theme);
  const zoomModeRef = useRef<number>(zoomMode);
  const northUpRef = useRef<number>(northUp);
  const routeRef = useRef<RouteGeometry | null>(null);
  const lastFixRef = useRef<NativeLocationFix | null>(null);
  const lastPoseTsRef = useRef<number>(0);
  const routeIdRef = useRef<number>(1);
  const datasetVerRef = useRef<number>(20261217);
  const hadLanesRef = useRef<boolean>(false);
  const demoStepRef = useRef<number>(0);
  const demoRunningRef = useRef<boolean>(demoRunning);
  const parsedDestRef = useRef<ParsedGoogleMapsLink | null>(parsedDest);
  const apiKeyRef = useRef<string>(apiKey);
  const providerRef = useRef<RoutingProvider>(provider);
  const lastSentRouteStartRef = useRef<number>(-1);
  const lastSentManKeyRef = useRef<string>('');
  const lastTripMinRef = useRef<number>(-1);
  const lastTripRemRef = useRef<number>(-1);
  const sessionRef = useRef<MotoNavSession | null>(null);

  linkKindRef.current = linkKind;
  connectedRef.current = connected;
  themeRef.current = theme;
  zoomModeRef.current = zoomMode;
  northUpRef.current = northUp;
  demoRunningRef.current = demoRunning;
  parsedDestRef.current = parsedDest;
  apiKeyRef.current = apiKey;
  providerRef.current = provider;

  // Create MotoNavSession once so HELLO / queue / epoch are never reset mid-handshake
  if (!sessionRef.current) {
    const bridgeLink: TransportLink = {
      name: 'NATIVE',
      isConnected: () => connectedRef.current,
      maxWriteLen: () => (linkKindRef.current === 'ble' ? native?.bleMaxWriteLen() ?? 20 : 244),
      canSendWriteWithoutResponse: () =>
        linkKindRef.current === 'ble' ? native?.bleCanWrite() ?? false : true,
      write: (bytes: Uint8Array): boolean => {
        if (!native) return false;
        const b64 = bytesToBase64(bytes);
        if (linkKindRef.current === 'ble') return native.bleWriteBase64(b64);
        return native.tcpWriteBase64(b64);
      },
    };
    sessionRef.current = new MotoNavSession(bridgeLink, {
      onStatus: (st, epochChanged) => {
        setStatusLog(
          `ESP HW=${st.hw} ${st.w}x${st.h} epoch=${st.cacheEpoch.toString(16)}` +
            (epochChanged ? ' (resync tiles)' : ''),
        );
      },
      onReliableFailed: (t, seq) => {
        setStatusLog(`Retry failed type=${t} seq=${seq}`);
      },
    });
  }

  // Load bundled Hanoi offline map + signs + lane corridors once on startup
  useEffect(() => {
    laneDb.loadJson(hanoiLanesJson);
    signTracker.loadExtraJson(vnExtraSignsJson);
    if (native?.openBundledMap) {
      const info = native.openBundledMap();
      if (info.ok) {
        datasetVerRef.current = info.datasetVer || 20261217;
        if (info.signsB64) {
          try {
            signTracker.loadMnsg(base64ToBytes(info.signsB64));
          } catch {
            // Keep extra JSON signs active even if MNSG fails
          }
        }
        setMapSummary(`hanoi.mnav (${info.tileCount} ô)`);
      } else {
        setMapSummary('Không tìm thấy hanoi.mnav trong bundle');
      }
    }
    const pollId = setInterval(() => sessionRef.current?.poll(Date.now()), 250);
    return () => clearInterval(pollId);
  }, [native, laneDb, signTracker]);

  const sendActiveManeuvers = (geom: RouteGeometry, sCurM: number, force = false) => {
    const sess = sessionRef.current;
    if (!sess || !connectedRef.current) return;
    const cur = geom.activeManeuver(sCurM);
    const nxt = geom.nextManeuver(sCurM);
    const key = `${geom.routeId}:${Math.round(cur.sTurnM)}:${cur.type}:${cur.street}:${nxt ? Math.round(nxt.sTurnM) : -1}`;
    if (!force && key === lastSentManKeyRef.current) return;
    lastSentManKeyRef.current = key;
    sess.sendManeuver({
      routeId: geom.routeId,
      sTurnDm: Math.round(cur.sTurnM * 10) >>> 0,
      type: cur.type,
      exitOrMod: cur.exitOrMod,
      sNextDm: nxt ? Math.round(nxt.sTurnM * 10) >>> 0 : 0,
      nextType: nxt ? nxt.type : 0,
      street: cur.street,
    });
  };

  const sendSlidingRouteChunk = (geom: RouteGeometry, sCurM: number, force = false) => {
    const sess = sessionRef.current;
    if (!sess || !connectedRef.current) return;
    const targetS = Math.max(0.0, sCurM - 50.0);
    let startIdx = 0;
    for (let i = 0; i < geom.sM.length; i++) {
      if (geom.sM[i] <= targetS) startIdx = i;
      else break;
    }
    const prev = lastSentRouteStartRef.current;
    const needsSend =
      force ||
      prev < 0 ||
      (startIdx - prev >= 400 && geom.ptsU.length - prev > 700);
    if (!needsSend) return;
    lastSentRouteStartRef.current = startIdx;
    const slice = geom.ptsU.slice(startIdx, Math.min(geom.ptsU.length, startIdx + 700));
    if (slice.length >= 2) {
      sess.sendRouteChunk({
        routeId: geom.routeId,
        s0Dm: Math.round(geom.sM[startIdx] * 10) >>> 0,
        pts: slice,
      });
    }
  };

  const triggerAutoReroute = async (fix: NativeLocationFix) => {
    const dest = parsedDestRef.current;
    const key = apiKeyRef.current.trim();
    if (!dest || dest.lat === null || dest.lon === null || !key) {
      navMachine.markRerouteFailed();
      return;
    }
    try {
      const origin: [number, number] = [fix.lat, fix.lon];
      const norm =
        providerRef.current === 'goong'
          ? await fetchGoongRoute(origin, [dest.lat, dest.lon], key)
          : await fetchGoogleRoute(origin, [dest.lat, dest.lon], key, 'vn.motonav.companion');
      const rid = ++routeIdRef.current;
      const geom = toRouteGeometry(rid, norm);
      routeRef.current = geom;
      navMachine.setRoute(geom);
      lastSentRouteStartRef.current = -1;
      lastSentManKeyRef.current = '';
      sendSlidingRouteChunk(geom, 0, true);
      sendActiveManeuvers(geom, 0, true);
      setStatusLog(`Đã tính lại tuyến ${providerRef.current.toUpperCase()} (${Math.round(geom.totalM)} m)`);
    } catch (err: any) {
      navMachine.markRerouteFailed();
      setStatusLog(`Lỗi tính lại tuyến: ${err?.message || err}`);
    }
  };

  const sendBootstrapHandshake = (latDeg: number) => {
    const sess = sessionRef.current;
    if (!sess) return;
    const now = new Date();
    const nowMin = now.getHours() * 60 + now.getMinutes();
    const route = routeRef.current;
    const remDistM = route ? Math.round(route.totalM) : 0;
    sess.sendHello({
      protoVer: 2,
      flags: 0x01,
      cosLat0Q15: cosLat0Q15(latDeg),
      phoneMonotonicMs: Date.now() >>> 0,
      datasetVer: datasetVerRef.current,
    });
    sess.sendTripClock({
      remDistM,
      etaMin: 0,
      nowMin,
      phoneBat: 90,
      screenMode: 1,
    });
    lastTripMinRef.current = nowMin;
    lastTripRemRef.current = remDistM;
    sess.sendViewCfg({
      zoomMode: zoomModeRef.current,
      theme: themeRef.current,
      brightness: themeRef.current === 1 ? 100 : 75,
      rotation: northUpRef.current,
    });
  };

  const processFixAndStream = (fix: NativeLocationFix) => {
    lastFixRef.current = fix;
    setLastFix(fix);
    const now = Date.now();
    if (lastPoseTsRef.current > 0) {
      setMaxPoseGapMs((prev) => Math.max(prev, now - lastPoseTsRef.current));
    }
    lastPoseTsRef.current = now;

    const [xU, yU] = latLonToUnits(fix.lat, fix.lon);
    const est = navMachine.step({
      tS: fix.tMs / 1000.0,
      xU,
      yU,
      speedMps: fix.speedMps,
      courseDeg: fix.courseDeg,
      courseAccDeg: fix.courseAccDeg,
      hAccM: fix.hAccM,
      gpsOk: fix.gpsOk,
    });

    const sess = sessionRef.current;
    if (!sess || !connectedRef.current) return;

    const route = routeRef.current;
    sess.sendPose(
      estimateToPoseMsg(est, now & 0xffff, 0, Math.round(fix.hAccM), route !== null, false),
    );

    if (route) {
      if (est.rerouteTriggered) {
        void triggerAutoReroute(fix);
      } else {
        const sCur = est.sM ?? 0;
        sendSlidingRouteChunk(route, sCur, false);
        sendActiveManeuvers(route, sCur, false);
      }
    }

    // Stream ONLY the exact 3x3 (9 slots) surrounding .mnav tiles so LRU never evicts ahead of the rider
    if (native) {
      const tx0 = tileIndexOf(est.xU);
      const ty0 = tileIndexOf(est.yU);
      sess.pruneSentTilesOutside(tx0, ty0, 1);
      let newlySent = 0;
      const offsets: Array<[number, number]> = [
        [0, 0],
        [0, 1],
        [0, -1],
        [-1, 0],
        [1, 0],
        [-1, 1],
        [1, 1],
        [-1, -1],
        [1, -1],
      ];
      for (const [dx, dy] of offsets) {
        const tx = tx0 + dx;
        const ty = ty0 + dy;
        if (!sess.hasTileSent(tx, ty)) {
          const b64 = native.getMnavTileBase64(tx, ty);
          if (b64) {
            sess.sendRawTile(tx, ty, base64ToBytes(b64), false, now);
            newlySent += 1;
          }
        }
      }
      if (newlySent > 0) {
        setTilesSentCount((c) => c + newlySent);
      }
    }

    const laneMatch = laneDb.match(est.xU, est.yU, est.headingDeg);
    if (laneMatch) {
      sess.sendLaneInfo(laneMatch);
      hadLanesRef.current = true;
    } else if (hadLanesRef.current) {
      sess.sendLaneInfo({ lanes: [], flags: 0, distM: 0 });
      hadLanesRef.current = false;
    }

    const signMsg = signTracker.evaluate(
      est.xU,
      est.yU,
      est.headingDeg,
      est.speedMps,
      route,
      est.sM,
      est.snapped,
    );
    sess.sendTrafficSign(signMsg);

    const d = new Date();
    const nowMin = d.getHours() * 60 + d.getMinutes();
    const remDistM = route ? Math.max(0, Math.round(route.totalM - (est.sM ?? 0))) : 0;
    if (nowMin !== lastTripMinRef.current || Math.abs(remDistM - lastTripRemRef.current) >= 50) {
      lastTripMinRef.current = nowMin;
      lastTripRemRef.current = remDistM;
      sess.sendTripClock({
        remDistM,
        etaMin: 0,
        nowMin,
        phoneBat: 90,
        screenMode: 0xff, // sentinel preserves hardware button screen_mode
      });
    }
  };

  // AppState discipline: release UI tree when entering background (<40 MB jetsam budget)
  useEffect(() => {
    const sub = AppState.addEventListener('change', (next) => {
      setInForeground(next === 'active');
    });
    return () => sub.remove();
  }, []);

  // Subscribe once to native events (never torn down when demoRunning toggles)
  useEffect(() => {
    if (!native?.addListener) return;
    const onConnectedNow = () => {
      connectedRef.current = true;
      setConnected(true);
      setTilesSentCount(0);
      lastSentRouteStartRef.current = -1;
      lastSentManKeyRef.current = '';
      lastTripMinRef.current = -1;
      lastTripRemRef.current = -1;
      sessionRef.current?.resetSession();
      const seedLat = lastFixRef.current?.lat ?? 21.0285;
      sendBootstrapHandshake(seedLat);
      if (routeRef.current) {
        sendSlidingRouteChunk(routeRef.current, navMachine.sPrevM, true);
        sendActiveManeuvers(routeRef.current, navMachine.sPrevM, true);
      }
      if (lastFixRef.current) {
        processFixAndStream(lastFixRef.current);
      }
    };

    const subs = [
      native.addListener('onBleState', (ev) => {
        if (ev.state === 'connected') {
          onConnectedNow();
        } else if (ev.state === 'reconnecting' || ev.state === 'disconnected' || ev.state === 'discovering') {
          connectedRef.current = false;
          setConnected(false);
        }
        setStatusLog(`BLE: ${ev.state}`);
      }),
      native.addListener('onTcpState', (ev) => {
        const s = String(ev.state);
        if (s.includes('ready')) {
          onConnectedNow();
        } else {
          connectedRef.current = false;
          setConnected(false);
        }
        setStatusLog(`TCP: ${s}`);
      }),
      native.addListener('onLocationAuth', (ev) => {
        if (ev?.error) setStatusLog(`GPS lỗi: ${ev.error}`);
        else setStatusLog(`Quyền GPS: status=${ev?.status}`);
      }),
      native.addListener('onBleReady', () => sessionRef.current?.flush()),
      native.addListener('onBleRxBytes', (ev) => {
        sessionRef.current?.onRxBytes(base64ToBytes(ev.b64));
      }),
      native.addListener('onTcpRxBytes', (ev) => {
        sessionRef.current?.onRxBytes(base64ToBytes(ev.b64));
      }),
      native.addListener('onLocationFix', (fix: NativeLocationFix) => {
        if (!demoRunningRef.current) {
          processFixAndStream(fix);
        }
      }),
    ];
    return () => subs.forEach((s) => s.remove());
  }, [native]);

  // Real-time 50 km/h (4 Hz) Phạm Văn Đồng demo loop snapped strictly to real OSM road centerline
  useEffect(() => {
    if (!demoRunning) return;
    const PVD_CHAIN: Array<[number, number]> = [
      [21.04624, 105.78145], [21.04690, 105.78149], [21.04745, 105.78154],
      [21.04872, 105.78164], [21.04932, 105.78168], [21.05473, 105.78225],
      [21.05871, 105.78322], [21.05895, 105.78322], [21.06019, 105.78355],
      [21.06434, 105.78463], [21.06661, 105.78516], [21.06768, 105.78537],
      [21.06831, 105.78545], [21.06848, 105.78546], [21.06905, 105.78549],
      [21.06951, 105.78550], [21.07521, 105.78598], [21.07665, 105.78647],
      [21.07913, 105.78812], [21.07996, 105.78845],
    ];
    const ptsU = PVD_CHAIN.map(([la, lo]) => latLonToUnits(la, lo));
    const cosLat = cosLat0Q15(21.06) / 32768.0;
    const demoGeom = new RouteGeometry(
      9001,
      ptsU,
      cosLat,
      [{ sTurnM: 3650.0, type: MAN_RIGHT, exitOrMod: 0, street: 'CẦU THĂNG LONG' }],
    );
    const totalM = Math.max(10.0, demoGeom.totalM);
    routeRef.current = demoGeom;
    navMachine.setRoute(demoGeom);
    lastSentRouteStartRef.current = -1;
    lastSentManKeyRef.current = '';
    if (connectedRef.current) {
      sendSlidingRouteChunk(demoGeom, 0, true);
      sendActiveManeuvers(demoGeom, 0, true);
    }

    const sampleLatLonAtS = (curS: number): { lat: number; lon: number; hdg: number } => {
      const sClamped = Math.max(0.0, Math.min(totalM, curS));
      for (let i = 0; i < demoGeom.sM.length - 1; i++) {
        const s0 = demoGeom.sM[i];
        const s1 = demoGeom.sM[i + 1];
        if (sClamped <= s1 || i === demoGeom.sM.length - 2) {
          const ds = Math.max(1e-6, s1 - s0);
          const f = Math.max(0.0, Math.min(1.0, (sClamped - s0) / ds));
          const [la0, lo0] = PVD_CHAIN[i];
          const [la1, lo1] = PVD_CHAIN[i + 1];
          const hdg = headingOfVec(ptsU[i + 1][0] - ptsU[i][0], ptsU[i + 1][1] - ptsU[i][1]);
          return { lat: la0 + f * (la1 - la0), lon: lo0 + f * (lo1 - lo0), hdg };
        }
      }
      const last = PVD_CHAIN[PVD_CHAIN.length - 1];
      return { lat: last[0], lon: last[1], hdg: 10.0 };
    };

    const speedMps = 50.0 / 3.6; // ~13.89 m/s (~3.47m per 250ms tick -> smooth 30fps DR)
    let sM = 0.0;
    let lastMs = Date.now();
    const emitTick = (nowMs: number, curS: number) => {
      const pos = sampleLatLonAtS(curS);
      processFixAndStream({
        tMs: nowMs,
        lat: pos.lat,
        lon: pos.lon,
        speedMps,
        courseDeg: pos.hdg,
        courseAccDeg: 5.0,
        hAccM: 5.0,
        gpsOk: true,
      });
    };

    emitTick(lastMs, 0.0);
    const id = setInterval(() => {
      const now = Date.now();
      const dtS = Math.min(0.5, Math.max(0.05, (now - lastMs) / 1000.0));
      lastMs = now;
      sM += speedMps * dtS;
      if (sM >= totalM) {
        sM = 0.0;
        navMachine.setRoute(demoGeom);
      }
      emitTick(now, sM);
    }, 250);

    return () => {
      clearInterval(id);
      if (routeRef.current?.routeId === 9001) {
        routeRef.current = null;
        navMachine.route = null;
        navMachine.snapped = false;
        navMachine.offRoute = false;
      }
    };
  }, [demoRunning]);

  const switchLinkKind = (next: LinkKind) => {
    if (next === linkKindRef.current) return;
    if (native) {
      if (linkKindRef.current === 'ble') native.disconnectBle();
      else native.disconnectTcp();
    }
    connectedRef.current = false;
    setConnected(false);
    sessionRef.current?.resetSession();
    setLinkKind(next);
  };

  const toggleConnection = () => {
    if (!native) {
      setStatusLog('Cần Expo Dev Client trên iPhone để mở BLE / TCP / GPS nền.');
      return;
    }
    if (connectedRef.current) {
      if (linkKind === 'ble') native.disconnectBle();
      else native.disconnectTcp();
      native.stopLocation();
      connectedRef.current = false;
      setConnected(false);
      sessionRef.current?.resetSession();
    } else {
      sessionRef.current?.resetSession();
      native.startLocation(activityMode);
      if (linkKind === 'ble') native.connectBle(null);
      else native.connectTcp(tcpHost.trim(), parseInt(tcpPort, 10) || 9021);
    }
  };

  const handleResolveLink = async () => {
    try {
      const res = await resolveGoogleMapsLink(mapsLink);
      setParsedDest(res);
      setStatusLog(
        res.lat !== null
          ? `Đích (${res.kind}): ${res.lat.toFixed(5)}, ${res.lon?.toFixed(5)}`
          : `Query: ${res.addressQuery || 'không rõ'}`,
      );
    } catch (err: any) {
      setStatusLog(`Lỗi đọc link: ${err?.message || err}`);
    }
  };

  const handleStartRoute = async () => {
    if (!parsedDest || parsedDest.lat === null || parsedDest.lon === null) {
      setStatusLog('Hãy dán & xác nhận tọa độ đích từ link Google Maps trước.');
      return;
    }
    try {
      const origin: [number, number] = lastFix ? [lastFix.lat, lastFix.lon] : [21.0285, 105.8542];
      const dest: [number, number] = [parsedDest.lat, parsedDest.lon];
      const norm =
        provider === 'goong'
          ? await fetchGoongRoute(origin, dest, apiKey.trim())
          : await fetchGoogleRoute(origin, dest, apiKey.trim(), 'vn.motonav.companion');
      const rid = ++routeIdRef.current;
      const geom = toRouteGeometry(rid, norm);
      routeRef.current = geom;
      navMachine.setRoute(geom);
      lastSentRouteStartRef.current = -1;
      lastSentManKeyRef.current = '';
      sendSlidingRouteChunk(geom, 0, true);
      sendActiveManeuvers(geom, 0, true);
      setStatusLog(`Tuyến ${provider.toUpperCase()} (${Math.round(geom.totalM)} m, ${norm.alleySteps} bước hẻm)`);
    } catch (err: any) {
      setStatusLog(`Lỗi tìm đường: ${err?.message || err}`);
    }
  };

  const applyViewCfg = (nextZoom: number, nextTheme: 0 | 1, nextRot: number) => {
    setZoomMode(nextZoom);
    setTheme(nextTheme);
    setNorthUp(nextRot);
    zoomModeRef.current = nextZoom;
    themeRef.current = nextTheme;
    northUpRef.current = nextRot;
    sessionRef.current?.sendViewCfg({
      zoomMode: nextZoom,
      theme: nextTheme,
      brightness: nextTheme === 1 ? 100 : 75,
      rotation: nextRot,
    });
  };

  const handleTapPin = (signType: number, value: number, label: string) => {
    const lat = lastFix?.lat ?? 21.0285;
    const lon = lastFix?.lon ?? 105.8542;
    const hdg = lastFix?.courseDeg && lastFix.courseDeg >= 0 ? lastFix.courseDeg : 0;
    pinStore.addSignPin(signType, value, lat, lon, hdg, label);
    signTracker.loadExtraJson({
      speed_zones: [],
      alerts: [{ lat, lon, sign_type: signType, value, heading_deg: hdg }],
    });
    setPinCount(pinStore.getSignPins().length);
    setStatusLog(`Đã ghim ${label} @ ${lat.toFixed(5)}, ${lon.toFixed(5)}`);
  };

  if (!inForeground) {
    return <View style={styles.bgContainer} />;
  }

  const curUnits = lastFix ? latLonToUnits(lastFix.lat, lastFix.lon) : null;

  return (
    <SafeAreaView style={styles.container}>
      <StatusBar style="light" />
      <ScrollView contentContainerStyle={styles.scroll}>
        <Text style={styles.title}>MotoNav v2.1 Companion</Text>
        <Text style={styles.sub}>{statusLog}</Text>
        <Text style={styles.metric}>
          Map: {mapSummary} | Đã gửi: {tilesSentCount} ô
        </Text>

        <View style={styles.card}>
          <Text style={styles.label}>Kết nối & GPS nền</Text>
          <View style={styles.row}>
            <Pressable style={[styles.chip, linkKind === 'tcp' && styles.chipOn]} onPress={() => switchLinkKind('tcp')}>
              <Text style={styles.chipTxt}>TCP LAN</Text>
            </Pressable>
            <Pressable style={[styles.chip, linkKind === 'ble' && styles.chipOn]} onPress={() => switchLinkKind('ble')}>
              <Text style={styles.chipTxt}>BLE ESP32</Text>
            </Pressable>
            <Pressable
              style={[styles.chip, activityMode === 'otherNavigation' && styles.chipOn]}
              onPress={() => {
                const next: ActivityMode =
                  activityMode === 'otherNavigation' ? 'automotiveNavigation' : 'otherNavigation';
                setActivityMode(next);
                native?.setActivityMode(next);
              }}
            >
              <Text style={styles.chipTxt}>{activityMode === 'otherNavigation' ? 'OtherNav' : 'AutoNav'}</Text>
            </Pressable>
          </View>
          {linkKind === 'tcp' && (
            <View style={styles.row}>
              <TextInput style={[styles.input, { flex: 2 }]} value={tcpHost} onChangeText={setTcpHost} placeholder="IP Windows" placeholderTextColor="#667" />
              <TextInput style={[styles.input, { flex: 1 }]} value={tcpPort} onChangeText={setTcpPort} placeholder="9021" placeholderTextColor="#667" />
            </View>
          )}
          <View style={styles.row}>
            <Pressable style={[styles.btn, { flex: 1 }, connected && styles.btnWarn]} onPress={toggleConnection}>
              <Text style={styles.btnTxt}>{connected ? 'Ngắt kết nối' : 'Kết nối & GPS'}</Text>
            </Pressable>
            <Pressable
              style={[styles.btn, styles.btnGreen, { flex: 1 }, demoRunning && styles.btnWarn]}
              onPress={() => {
                demoStepRef.current = 0;
                const next = !demoRunning;
                demoRunningRef.current = next;
                setDemoRunning(next);
              }}
            >
              <Text style={styles.btnTxt}>{demoRunning ? 'Dừng Demo HN' : 'Demo Phạm Văn Đồng'}</Text>
            </Pressable>
          </View>
        </View>

        <View style={styles.card}>
          <Text style={styles.label}>Định tuyến xe máy ({provider.toUpperCase()})</Text>
          <View style={styles.row}>
            <Pressable style={[styles.chip, provider === 'goong' && styles.chipOn]} onPress={() => setProvider('goong')}>
              <Text style={styles.chipTxt}>Goong Moto</Text>
            </Pressable>
            <Pressable style={[styles.chip, provider === 'google' && styles.chipOn]} onPress={() => setProvider('google')}>
              <Text style={styles.chipTxt}>Google 2W</Text>
            </Pressable>
          </View>
          <TextInput style={styles.input} value={apiKey} onChangeText={setApiKey} placeholder="API Key (Goong / Google)" placeholderTextColor="#667" secureTextEntry />
          <TextInput style={styles.input} value={mapsLink} onChangeText={setMapsLink} placeholder="Dán link maps.app.goo.gl hoặc URL đích" placeholderTextColor="#667" />
          <View style={styles.row}>
            <Pressable style={[styles.btn, { flex: 1 }]} onPress={handleResolveLink}>
              <Text style={styles.btnTxt}>Giải mã đích</Text>
            </Pressable>
            <Pressable style={[styles.btn, styles.btnGreen, { flex: 1 }]} onPress={handleStartRoute}>
              <Text style={styles.btnTxt}>Dẫn đường</Text>
            </Pressable>
          </View>
        </View>

        <View style={styles.card}>
          <Text style={styles.label}>Hiển thị & Ghi biển Hà Nội (1 chạm: {pinCount})</Text>
          <View style={styles.row}>
            <Pressable style={styles.chip} onPress={() => applyViewCfg(zoomMode >= 6 ? 0 : zoomMode + 1, theme, northUp)}>
              <Text style={styles.chipTxt}>Zoom: {zoomMode === 0 ? 'Auto' : `M${zoomMode}`}</Text>
            </Pressable>
            <Pressable style={styles.chip} onPress={() => applyViewCfg(zoomMode, theme === 0 ? 1 : 0, northUp)}>
              <Text style={styles.chipTxt}>{theme === 0 ? 'Đêm' : 'Nắng gắt'}</Text>
            </Pressable>
            <Pressable style={styles.chip} onPress={() => applyViewCfg(zoomMode, theme, northUp === 0 ? 1 : 0)}>
              <Text style={styles.chipTxt}>{northUp ? 'Khóa Bắc' : 'Theo xe'}</Text>
            </Pressable>
          </View>
          <View style={styles.row}>
            <Pressable style={styles.chip} onPress={() => handleTapPin(SIGN_CAM_RED_LIGHT, 0, 'Cam đèn đỏ')}>
              <Text style={styles.chipTxt}>+ Cam đèn đỏ</Text>
            </Pressable>
            <Pressable style={styles.chip} onPress={() => handleTapPin(SIGN_CAM_SPEED, 50, 'Cam 50 km/h')}>
              <Text style={styles.chipTxt}>+ Cam 50</Text>
            </Pressable>
          </View>
          <Text style={styles.metric}>
            GPS: {lastFix && curUnits ? `${lastFix.lat.toFixed(5)}, ${lastFix.lon.toFixed(5)} (${Math.round(lastFix.speedMps * 3.6)} km/h) [tile ${tileIndexOf(curUnits[0])},${tileIndexOf(curUnits[1])}]` : 'Chưa có fix'} | Max gap: {maxPoseGapMs} ms
          </Text>
        </View>
      </ScrollView>
    </SafeAreaView>
  );
}

const styles = StyleSheet.create({
  bgContainer: { flex: 1, backgroundColor: '#000' },
  container: { flex: 1, backgroundColor: '#0d1117' },
  scroll: { padding: 16, gap: 12 },
  title: { color: '#fff', fontSize: 22, fontWeight: '700' },
  sub: { color: '#8b949e', fontSize: 13 },
  card: { backgroundColor: '#161b22', borderRadius: 12, padding: 12, gap: 8, borderWidth: 1, borderColor: '#30363d' },
  label: { color: '#e6edf3', fontSize: 14, fontWeight: '600' },
  row: { flexDirection: 'row', gap: 8, flexWrap: 'wrap' },
  chip: { paddingVertical: 8, paddingHorizontal: 12, borderRadius: 8, backgroundColor: '#21262d' },
  chipOn: { backgroundColor: '#1f6feb' },
  chipTxt: { color: '#f0f6fc', fontSize: 13, fontWeight: '600' },
  input: { backgroundColor: '#0d1117', color: '#f0f6fc', borderRadius: 8, paddingHorizontal: 10, paddingVertical: 8, borderWidth: 1, borderColor: '#30363d' },
  btn: { backgroundColor: '#1f6feb', paddingVertical: 11, borderRadius: 8, alignItems: 'center' },
  btnGreen: { backgroundColor: '#238636' },
  btnWarn: { backgroundColor: '#da3633' },
  btnTxt: { color: '#fff', fontWeight: '700', fontSize: 14 },
  metric: { color: '#79c0ff', fontSize: 12 },
});
