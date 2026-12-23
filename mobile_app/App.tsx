import { useFonts } from 'expo-font';
import { StatusBar } from 'expo-status-bar';
import React, { useEffect, useRef, useState } from 'react';
import {
  Alert,
  AppState,
  Keyboard,
  Linking,
  Modal,
  Pressable,
  SafeAreaView,
  ScrollView,
  Settings,
  Share,
  StyleSheet,
  TextInput,
  View,
} from 'react-native';

import hanoiLanesJson from './src/data/hanoi_lanes.json';
import vnExtraSignsJson from './src/data/vn_extra_signs.json';
import {
  ZOOM_WIDTH_M,
  bleInfo,
  destInfo,
  fmtClock,
  fmtDist,
  gpsAuthProblem,
  hwName,
  maneuverIcon,
  minutesLeft,
  routeProblem,
  stepZoom,
  tcpInfo,
  type LinkInfo,
  type LinkState,
  type Problem,
} from './src/labels.ts';
import {
  base64ToBytes,
  bytesToBase64,
  loadNativeModule,
  type ActivityMode,
  type NativeLocationFix,
} from './src/native_bridge.ts';
import {
  HeadingSnapStateMachine,
  RouteGeometry,
  estimateToPoseMsg,
  gpsMode,
  hasArrived,
  type GpsMode,
  type NavEstimate,
} from './src/nav_engine.ts';
import {
  MAN_ARRIVE,
  MAN_NONE,
  MAN_RIGHT,
  MSG_ROUTE_CHUNK,
  SIGN_CAM_RED_LIGHT,
  SIGN_CAM_SPEED,
  SIGN_NO_MOTO_AHEAD,
  cosLat0Q15,
  latLonToUnits,
  tileIndexOf,
  unitsToLatLon,
} from './src/protocol_v2.ts';
import {
  fetchGoogleRoute,
  fetchGoongRoute,
  fetchValhallaRoute,
  normalizeRoutingPrefs,
  providerNeedsApiKey,
  resolveGoogleMapsLink,
  streetForDisplay,
  toRouteGeometry,
  type NormalizedRoute,
  type ParsedGoogleMapsLink,
  type RoutingProvider,
} from './src/route_adapter.ts';
import {
  LaneDatabase,
  TrafficSignTracker,
  UserPinStore,
  isLivePackFresh,
  validateLivePack,
  type UserSignPin,
  type ValidatedLivePack,
} from './src/signs_lanes.ts';
import { MapModal, type MapPin } from './src/MapModal';
import {
  alertTitle,
  classifyDestinationInput,
  fetchGoongPlaceDetail,
  findSavedPlace,
  pushRecentDest,
  removeSavedPlace,
  searchPlacesUnified,
  upsertSavedPlace,
  type PlaceSuggestion,
  type RecentDest,
  type SavedPlace,
} from './src/place_search.ts';
import { MotoNavSession, type TransportLink } from './src/transport.ts';
import { Button, Card, FONTS, Field, Icon, IconButton, Notice, RIDE, Segmented, Txt, s as ui, useColors } from './src/ui';

type LinkKind = 'ble' | 'tcp';

/** Everything that must survive an app restart. */
interface Prefs {
  linkKind: LinkKind;
  tcpHost: string;
  tcpPort: string;
  provider: RoutingProvider;
  apiKeys: Record<RoutingProvider, string>;
  activityMode: ActivityMode;
  theme: 0 | 1;
  zoomMode: number;
  northUp: 0 | 1;
  screenMode: 1 | 2;
  autoConnect: boolean;
  dataSyncUrl: string;
  pins: UserSignPin[];
  savedPlaces: SavedPlace[];
  recentDests: RecentDest[];
}

const PREFS_KEY = 'motonav.prefs';
const LIVE_PACK_KEY = 'motonav.live_pack';
const DEFAULT_PREFS: Prefs = {
  linkKind: 'tcp',
  tcpHost: '192.168.100.51',
  tcpPort: '9021',
  provider: 'valhalla',
  apiKeys: { valhalla: '', google: '', goong: '' },
  activityMode: 'otherNavigation',
  theme: 0,
  zoomMode: 0,
  northUp: 0,
  screenMode: 1,
  autoConnect: false,
  dataSyncUrl: '',
  pins: [],
  savedPlaces: [],
  recentDests: [],
};

const BUNDLED_LANES_UPDATED_AT =
  typeof (hanoiLanesJson as any).updated_at === 'string' ? (hanoiLanesJson as any).updated_at : '';

function loadLivePack(): ValidatedLivePack | null {
  try {
    const raw = Settings.get(LIVE_PACK_KEY);
    if (!raw || typeof raw !== 'string') return null;
    const pack = validateLivePack(JSON.parse(raw));
    return isLivePackFresh(pack.updatedAt, BUNDLED_LANES_UPDATED_AT) ? pack : null;
  } catch {
    return null;
  }
}

function saveLivePack(rawJson: string | null): void {
  Settings.set({ [LIVE_PACK_KEY]: rawJson ?? '' });
}

// ponytail: API keys sit in NSUserDefaults (app sandbox, unencrypted in phone backups).
// Move them to expo-secure-store if the app is ever shared beyond its owner.
function loadPrefs(): Prefs {
  try {
    const raw = JSON.parse(Settings.get(PREFS_KEY) || '{}');
    const routing = normalizeRoutingPrefs(raw?.provider, raw?.apiKeys);
    const screenMode: 1 | 2 = raw?.screenMode === 2 ? 2 : 1;
    return { ...DEFAULT_PREFS, ...raw, ...routing, screenMode };
  } catch {
    return DEFAULT_PREFS;
  }
}

const PROVIDER_NAME: Record<RoutingProvider, string> = {
  valhalla: 'OSM miễn phí',
  google: 'Google',
  goong: 'Goong',
};
const LINK_OFF: LinkInfo = { link: 'off', text: 'Chưa kết nối' };

interface ActiveRoute {
  geom: RouteGeometry;
  durationS: number;
  distanceM: number;
  coords: Array<[number, number]>;
  alleySteps: number;
  roundaboutSteps: number;
  demo: boolean;
}

interface Live {
  fix: NativeLocationFix;
  est: NavEstimate;
  sM: number;
}

// Phạm Văn Đồng centerline from OSM, ridden at a steady 50 km/h
const DEMO_SPEED_MPS = 50.0 / 3.6;
const DEMO_CHAIN: Array<[number, number]> = [
  [21.04624, 105.78145], [21.04690, 105.78149], [21.04745, 105.78154],
  [21.04872, 105.78164], [21.04932, 105.78168], [21.05473, 105.78225],
  [21.05871, 105.78322], [21.05895, 105.78322], [21.06019, 105.78355],
  [21.06434, 105.78463], [21.06661, 105.78516], [21.06768, 105.78537],
  [21.06831, 105.78545], [21.06848, 105.78546], [21.06905, 105.78549],
  [21.06951, 105.78550], [21.07521, 105.78598], [21.07665, 105.78647],
  [21.07913, 105.78812], [21.07996, 105.78845],
];

export default function App() {
  const c = useColors();
  const [fontsReady, fontsError] = useFonts(FONTS);

  const native = useRef(loadNativeModule()).current;
  const navMachine = useRef(new HeadingSnapStateMachine()).current;
  const laneDb = useRef(new LaneDatabase()).current;
  const signTracker = useRef(new TrafficSignTracker()).current;
  const pinStore = useRef(new UserPinStore()).current;

  const [prefs, setPrefsState] = useState<Prefs>(loadPrefs);
  const [inForeground, setInForeground] = useState(AppState.currentState !== 'background');
  const [settingsOpen, setSettingsOpen] = useState(false);
  const [link, setLinkState] = useState<LinkInfo>(LINK_OFF);
  const [notice, setNotice] = useState<Problem | null>(null);
  const [mapsLink, setMapsLink] = useState('');
  const [dest, setDest] = useState<ParsedGoogleMapsLink | null>(null);
  const [busy, setBusy] = useState<'link' | 'route' | null>(null);
  const [route, setRoute] = useState<ActiveRoute | null>(null);
  const [live, setLive] = useState<Live | null>(null);
  const [demoRunning, setDemoRunning] = useState(false);
  const [mapModal, setMapModal] = useState<null | 'pick' | 'ride'>(null);
  const [searchResults, setSearchResults] = useState<PlaceSuggestion[]>([]);
  const [liveSignSummary, setLiveSignSummary] = useState('');

  const [mapSummary, setMapSummary] = useState('Chưa nạp');
  const [dataSummary, setDataSummary] = useState('Chưa nạp');
  const [hasLivePack, setHasLivePack] = useState(false);
  const [syncBusy, setSyncBusy] = useState(false);
  const [syncMsg, setSyncMsg] = useState('');
  const [tilesSent, setTilesSent] = useState(0);
  const [maxGapMs, setMaxGapMs] = useState(0);
  const [device, setDevice] = useState('');
  const [lastEvent, setLastEvent] = useState(native ? 'Sẵn sàng' : 'Không có module native');

  // Native event handlers are subscribed once, so everything they read lives in refs
  const prefsRef = useRef(prefs);
  const linkRef = useRef<LinkState>('off');
  const wantLinkRef = useRef(false);
  const gpsModeRef = useRef<GpsMode>('off');
  const linkLostAtRef = useRef(0);
  const fixWaitersRef = useRef<Array<(fix: NativeLocationFix) => void>>([]);
  const routeRef = useRef<ActiveRoute | null>(null);
  const routeDestRef = useRef<[number, number] | null>(null);
  const routeReqRef = useRef(0);
  const linkReqRef = useRef(0);
  const mnsgBytesRef = useRef<Uint8Array | null>(null);
  const routeIdRef = useRef(1);
  const routeWindowRef = useRef<[number, number] | null>(null);
  const clearOwedRef = useRef(false);
  const lastManKeyRef = useRef('');
  const lastManSentMsRef = useRef(0);
  const lastFixRef = useRef<NativeLocationFix | null>(null);
  const lastEstRef = useRef<NavEstimate | null>(null);
  const lastPoseTsRef = useRef(0);
  const lastPoseSentMsRef = useRef(0);
  const lastTripMinRef = useRef(-1);
  const lastTripRemRef = useRef(-1);
  const datasetVerRef = useRef(20261217);
  const hadLanesRef = useRef(false);
  const lastSignSummaryRef = useRef('');
  const demoRunningRef = useRef(false);
  const sessionRef = useRef<MotoNavSession | null>(null);

  const setPrefs = (patch: Partial<Prefs>) => {
    prefsRef.current = { ...prefsRef.current, ...patch };
    setPrefsState(prefsRef.current);
    Settings.set({ [PREFS_KEY]: JSON.stringify(prefsRef.current) });
  };

  const setLink = (info: LinkInfo) => {
    linkRef.current = info.link;
    setLinkState(info);
  };

  // Create MotoNavSession once so HELLO / queue / epoch are never reset mid-handshake
  if (!sessionRef.current) {
    const isBle = () => prefsRef.current.linkKind === 'ble';
    const bridgeLink: TransportLink = {
      name: 'NATIVE',
      isConnected: () => linkRef.current === 'on',
      maxWriteLen: () => (isBle() ? native?.bleMaxWriteLen() ?? 20 : 244),
      canSendWriteWithoutResponse: () => (isBle() ? native?.bleCanWrite() ?? false : true),
      write: (bytes: Uint8Array): boolean => {
        if (!native) return false;
        const b64 = bytesToBase64(bytes);
        return isBle() ? native.bleWriteBase64(b64) : native.tcpWriteBase64(b64);
      },
    };
    sessionRef.current = new MotoNavSession(bridgeLink, {
      onStatus: (st) => setDevice(`${hwName(st.hw)}, ${st.w}×${st.h}`),
      onReliableFailed: (type, seq) => {
        if (type === MSG_ROUTE_CHUNK) routeWindowRef.current = null; // next fix sends it again
        setLastEvent(`Màn hình không nhận gói ${type} (seq ${seq})`);
      },
    });
  }

  /** GPS runs only while something needs it: full accuracy when active, standby after 2 min link loss. */
  const syncGps = () => {
    const next = gpsMode({
      wantLink: wantLinkRef.current,
      linkOn: linkRef.current === 'on',
      lostForMs: linkLostAtRef.current > 0 ? Date.now() - linkLostAtRef.current : 0,
      hasRealRoute: routeRef.current !== null && !routeRef.current.demo,
      waiting: fixWaitersRef.current.length > 0,
    });
    const prev = gpsModeRef.current;
    if (next === prev || !native) return;
    gpsModeRef.current = next;
    if (next !== 'off') {
      native.setLocationStandby(next === 'standby');
      if (prev === 'off') native.startLocation(prefsRef.current.activityMode);
    } else {
      native.stopLocation();
      if (!demoRunningRef.current) {
        lastFixRef.current = null;
        lastEstRef.current = null;
        setLive(null);
      }
    }
  };

  /** A real, recent GPS position. Never falls back to a made-up one. */
  const getFix = (): Promise<NativeLocationFix> => {
    const last = lastFixRef.current;
    if (last?.gpsOk && Date.now() - last.tMs < 5000) return Promise.resolve(last);
    return new Promise((resolve, reject) => {
      const waiter = (fix: NativeLocationFix) => {
        clearTimeout(timer);
        resolve(fix);
      };
      const timer = setTimeout(() => {
        fixWaitersRef.current = fixWaitersRef.current.filter((w) => w !== waiter);
        syncGps();
        reject(new Error('NO_GPS'));
      }, 20000);
      fixWaitersRef.current.push(waiter);
      syncGps();
    });
  };

  const sendManeuvers = (geom: RouteGeometry, sCurM: number, force = false) => {
    const sess = sessionRef.current;
    if (!sess || linkRef.current !== 'on') return;
    const cur = geom.activeManeuver(sCurM);
    const nxt = geom.nextManeuver(sCurM);
    const key = `${geom.routeId}:${Math.round(cur.sTurnM)}:${cur.type}:${cur.street}:${nxt ? Math.round(nxt.sTurnM) : -1}`;
    const now = Date.now();
    if (!force && key === lastManKeyRef.current && now - lastManSentMsRef.current < 5000) return;
    lastManKeyRef.current = key;
    lastManSentMsRef.current = now;
    sess.sendManeuver({
      routeId: geom.routeId,
      sTurnDm: Math.round(cur.sTurnM * 10) >>> 0,
      type: cur.type,
      exitOrMod: cur.exitOrMod,
      sNextDm: nxt ? Math.round(nxt.sTurnM * 10) >>> 0 : 0,
      nextType: nxt ? nxt.type : 0,
      street: streetForDisplay(cur.street),
    });
  };

  const sendRouteWindow = (geom: RouteGeometry, sCurM: number, force = false) => {
    const sess = sessionRef.current;
    if (!sess || linkRef.current !== 'on') return;
    const sent = routeWindowRef.current;
    if (!force && sent && !geom.isWindowStale(sent, sCurM)) return;
    const [start, end] = geom.routeWindow(sCurM);
    routeWindowRef.current = [start, end];
    if (end - start < 2) return;
    sess.sendRouteChunk({
      routeId: geom.routeId,
      s0Dm: Math.round(geom.sM[start] * 10) >>> 0,
      pts: geom.ptsU.slice(start, end),
    });
  };

  /** Takes the old line and turn arrow off the display: a 1-point route is not drawn. */
  const sendRouteCleared = () => {
    const sess = sessionRef.current;
    clearOwedRef.current = linkRef.current !== 'on';
    if (!sess || clearOwedRef.current) return;
    const routeId = ++routeIdRef.current;
    const at = lastFixRef.current;
    sess.sendRouteChunk({ routeId, s0Dm: 0, pts: [at ? latLonToUnits(at.lat, at.lon) : [0, 0]] });
    // The text only shows on firmware that predates MAN_NONE clearing the turn card
    sess.sendManeuver({
      routeId,
      sTurnDm: 0,
      type: MAN_NONE,
      exitOrMod: 0,
      sNextDm: 0,
      nextType: 0,
      street: 'Đã dừng dẫn đường',
    });
  };

  const applyRoute = (next: ActiveRoute | null) => {
    routeRef.current = next;
    setRoute(next);
    navMachine.setRoute(next?.geom ?? null);
    routeWindowRef.current = null;
    lastManKeyRef.current = '';
    lastManSentMsRef.current = 0;
    if (next) {
      clearOwedRef.current = false;
      sendRouteWindow(next.geom, 0, true);
      sendManeuvers(next.geom, 0, true);
    } else {
      sendRouteCleared();
    }
    syncGps();
  };

  const requestRoute = (fix: NativeLocationFix, to: [number, number]): Promise<NormalizedRoute> => {
    const { provider, apiKeys } = prefsRef.current;
    const from: [number, number] = [fix.lat, fix.lon];
    if (provider === 'valhalla') return fetchValhallaRoute(from, to);
    const key = (apiKeys[provider] ?? '').trim();
    return provider === 'goong'
      ? fetchGoongRoute(from, to, key)
      : fetchGoogleRoute(from, to, key, 'vn.motonav.companion');
  };

  const toActiveRoute = (norm: NormalizedRoute): ActiveRoute => ({
    geom: toRouteGeometry(++routeIdRef.current, norm),
    durationS: norm.durationS,
    distanceM: norm.distanceM,
    coords: norm.provider === 'google' ? [] : norm.coords, // Google's terms: not on an Apple map
    alleySteps: norm.alleySteps,
    roundaboutSteps: norm.roundaboutSteps,
    demo: false,
  });

  const reroute = async (fix: NativeLocationFix) => {
    const to = routeDestRef.current;
    if (!to) {
      navMachine.markRerouteFailed();
      return;
    }
    const req = ++routeReqRef.current;
    try {
      const norm = await requestRoute(fix, to);
      if (req !== routeReqRef.current) return; // the rider stopped or picked another route meanwhile
      applyRoute(toActiveRoute(norm));
      setNotice(null);
      setLastEvent(`Đã tính lại tuyến, ${fmtDist(norm.distanceM)}`);
    } catch (err) {
      if (req !== routeReqRef.current) return;
      navMachine.markRerouteFailed();
      setNotice(routeProblem(err));
    }
  };

  const sendViewCfg = () => {
    if (linkRef.current !== 'on') return;
    const { theme, zoomMode, northUp } = prefsRef.current;
    sessionRef.current?.sendViewCfg({ zoomMode, theme, brightness: theme === 1 ? 100 : 75, rotation: northUp });
  };

  const sendTripClock = (remDistM: number, force: boolean) => {
    const now = new Date();
    const nowMin = now.getHours() * 60 + now.getMinutes();
    if (!force && nowMin === lastTripMinRef.current && Math.abs(remDistM - lastTripRemRef.current) < 50) return;
    lastTripMinRef.current = nowMin;
    lastTripRemRef.current = remDistM;
    const r = routeRef.current;
    sessionRef.current?.sendTripClock({
      remDistM,
      etaMin: r ? minutesLeft(r.durationS, r.geom.totalM, remDistM) : 0,
      nowMin,
      phoneBat: 255, // unknown: the app does not read the battery
      screenMode: prefsRef.current.screenMode,
    });
  };

  const remainingM = (sM: number) =>
    routeRef.current ? Math.max(0, Math.round(routeRef.current.geom.totalM - sM)) : 0;

  const onFix = (fix: NativeLocationFix) => {
    lastFixRef.current = fix;
    if (fix.gpsOk) {
      const waiters = fixWaitersRef.current;
      fixWaitersRef.current = [];
      waiters.forEach((w) => w(fix));
    }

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
    // While briefly off the line est.sM is null: keep the last known progress, not the start of the route
    const sM = est.sM ?? navMachine.sPrevM;
    lastEstRef.current = est;
    setLive({ fix, est, sM });

    const active = routeRef.current;
    if (active && !active.demo && hasArrived(est, sM, active.geom.totalM)) {
      stopRoute();
      setNotice({ text: 'Đã đến nơi. Đã tắt dẫn đường.' });
    } else if (est.rerouteTriggered) {
      void reroute(fix);
    }

    const sess = sessionRef.current;
    if (!sess || linkRef.current !== 'on') return;

    const now = Date.now();
    if (lastPoseTsRef.current > 0) {
      const gap = now - lastPoseTsRef.current;
      setMaxGapMs((prev) => Math.max(prev, gap));
    }
    lastPoseTsRef.current = now;

    const geom = routeRef.current?.geom ?? null;
    sess.sendPose(estimateToPoseMsg(est, now & 0xffff, 0, Math.round(fix.hAccM), geom !== null, false));
    lastPoseSentMsRef.current = now;
    if (geom) {
      sendRouteWindow(geom, sM);
      sendManeuvers(geom, sM);
    }

    // Stream ONLY the exact 3x3 (9 slots) surrounding .mnav tiles so LRU never evicts ahead of the rider
    if (native) {
      const tx0 = tileIndexOf(est.xU);
      const ty0 = tileIndexOf(est.yU);
      sess.pruneSentTilesOutside(tx0, ty0, 1);
      let newlySent = 0;
      const offsets: Array<[number, number]> = [
        [0, 0], [0, 1], [0, -1], [-1, 0], [1, 0], [-1, 1], [1, 1], [-1, -1], [1, -1],
      ];
      for (const [dx, dy] of offsets) {
        const tx = tx0 + dx;
        const ty = ty0 + dy;
        if (sess.hasTileSent(tx, ty)) continue;
        const b64 = native.getMnavTileBase64(tx, ty);
        if (b64) {
          sess.sendRawTile(tx, ty, base64ToBytes(b64), false, now);
          newlySent += 1;
        }
      }
      if (newlySent > 0) setTilesSent((n) => n + newlySent);
    }

    const laneMatch = laneDb.match(est.xU, est.yU, est.headingDeg);
    if (laneMatch) {
      sess.sendLaneInfo(laneMatch);
      hadLanesRef.current = true;
    } else if (hadLanesRef.current) {
      sess.sendLaneInfo({ lanes: [], flags: 0, distM: 0 });
      hadLanesRef.current = false;
    }

    const signMsg = signTracker.evaluate(est.xU, est.yU, est.headingDeg, est.speedMps, geom, est.sM, est.snapped);
    sess.sendTrafficSign(signMsg);
    const sigParts: string[] = [];
    if (signMsg.speedLimitKmh > 0) sigParts.push(`Giới hạn ${signMsg.speedLimitKmh} km/h`);
    const topA = signMsg.alerts[0];
    if (topA) sigParts.push(`${alertTitle(topA.signType, topA.value)} · ${Math.max(0, Math.round(topA.distM))} m`);
    const nextSignSummary = sigParts.join(' · ');
    if (nextSignSummary !== lastSignSummaryRef.current) {
      lastSignSummaryRef.current = nextSignSummary;
      setLiveSignSummary(nextSignSummary);
    }
    sendTripClock(remainingM(sM), false);
  };

  const onLinkUp = () => {
    const sess = sessionRef.current;
    if (!sess) return;
    setNotice(null);
    setTilesSent(0);
    setMaxGapMs(0);
    lastPoseTsRef.current = 0;
    routeWindowRef.current = null;
    lastManKeyRef.current = '';
    lastManSentMsRef.current = 0;
    sess.resetSession();
    sess.sendHello({
      protoVer: 2,
      flags: 0x01,
      cosLat0Q15: cosLat0Q15(lastFixRef.current?.lat ?? 21.0285),
      phoneMonotonicMs: Date.now() >>> 0,
      datasetVer: datasetVerRef.current,
    });
    sendTripClock(remainingM(navMachine.sPrevM), true);
    sendViewCfg();
    if (routeRef.current) {
      sendRouteWindow(routeRef.current.geom, navMachine.sPrevM, true);
      sendManeuvers(routeRef.current.geom, navMachine.sPrevM, true);
    } else if (clearOwedRef.current) {
      sendRouteCleared();
    }
  };

  const onLinkEvent = (kind: LinkKind, info: LinkInfo, raw: string) => {
    setLastEvent(`${kind.toUpperCase()}: ${raw}`);
    if (kind !== prefsRef.current.linkKind) return; // late event from the link we just left
    if (!wantLinkRef.current) {
      setLink(LINK_OFF);
      return;
    }
    const wasOn = linkRef.current === 'on';
    setLink(info);
    if (info.link === 'on') {
      onLinkUp();
    } else {
      if (wasOn) linkLostAtRef.current = Date.now();
      if (info.link === 'off' && kind === 'tcp') {
        // TCP never retries by itself, so release the GPS; BLE keeps reconnecting natively
        wantLinkRef.current = false;
        if (wasOn) setLink({ link: 'off', text: 'Giả lập đã đóng kết nối', problem: true });
      }
    }
    syncGps();
  };

  const reloadLocalData = (packOverride?: ValidatedLivePack | null) => {
    const activePack = packOverride === undefined ? loadLivePack() : packOverride;
    laneDb.clear();
    signTracker.clear();
    if (activePack) {
      laneDb.loadJson(activePack.lanes);
      signTracker.loadExtraJson(activePack.signs);
    } else {
      laneDb.loadJson(hanoiLanesJson);
      signTracker.loadExtraJson(vnExtraSignsJson);
    }
    if (mnsgBytesRef.current) {
      try {
        signTracker.loadMnsg(mnsgBytesRef.current);
      } catch {
        setLastEvent('Dữ liệu biển báo Hà Nội bị lỗi, chỉ dùng biển tự ghim');
      }
    }
    signTracker.loadExtraJson(JSON.parse(pinStore.exportExtraSignsJson()));
    setHasLivePack(Boolean(activePack));
    setDataSummary(
      `${laneDb.segments.length} đoạn làn, ${signTracker.alerts.length} cảnh báo${activePack ? ' (Wi-Fi)' : ''}`,
    );
  };

  const syncLiveData = async () => {
    const url = prefsRef.current.dataSyncUrl.trim();
    if (!/^https?:\/\/\S+$/i.test(url)) {
      setSyncMsg('Nhập URL bắt đầu bằng http:// hoặc https://');
      return;
    }
    setSyncBusy(true);
    setSyncMsg('');
    const ctrl = new AbortController();
    const timer = setTimeout(() => ctrl.abort(), 10000);
    try {
      const resp = await fetch(url, { signal: ctrl.signal });
      if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
      const text = await resp.text();
      const validated = validateLivePack(JSON.parse(text));
      if (!isLivePackFresh(validated.updatedAt, BUNDLED_LANES_UPDATED_AT)) {
        setSyncMsg('Bỏ qua: gói này cũ hơn dữ liệu có sẵn trong app');
        return;
      }
      saveLivePack(text);
      reloadLocalData(validated);
      setSyncMsg(`Đã nạp ${validated.laneCount} đoạn làn, ${validated.alertCount} cảnh báo`);
    } catch (err: any) {
      setSyncMsg(`Lỗi tải dữ liệu: ${err?.name === 'AbortError' ? 'hết thời gian chờ' : String(err?.message || err)}`);
    } finally {
      clearTimeout(timer);
      setSyncBusy(false);
    }
  };

  const resetLiveData = () => {
    saveLivePack(null);
    reloadLocalData(null);
    setSyncMsg('Đã quay về dữ liệu gốc trong app');
  };

  // Load bundled Hanoi offline map + signs + lane corridors once on startup
  useEffect(() => {
    pinStore.restoreSignPins(prefsRef.current.pins);
    if (native?.openBundledMap) {
      const info = native.openBundledMap();
      if (info.ok) {
        datasetVerRef.current = info.datasetVer || 20261217;
        if (info.signsB64) {
          mnsgBytesRef.current = base64ToBytes(info.signsB64);
        }
        setMapSummary(`Hà Nội, ${info.tileCount} ô`);
      } else {
        setMapSummary('Không có trong app');
      }
    }
    reloadLocalData();
    const pollId = setInterval(() => {
      const now = Date.now();
      sessionRef.current?.poll(now);
      const lf = lastFixRef.current;
      const le = lastEstRef.current;
      if (
        linkRef.current === 'on' &&
        !demoRunningRef.current &&
        lf?.gpsOk &&
        le?.stopped &&
        now - lf.tMs < 120000 &&
        now - lastPoseSentMsRef.current >= 1000
      ) {
        sessionRef.current?.sendPose(
          estimateToPoseMsg(le, now & 0xffff, 0, Math.round(lf.hAccM), routeRef.current !== null, false),
        );
        lastPoseSentMsRef.current = now;
      }
      syncGps();
    }, 250);
    return () => clearInterval(pollId);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [native, laneDb, signTracker, pinStore]);

  // Release the UI tree in background (<40 MB jetsam budget). "inactive" is only a
  // permission prompt or Control Center on top, so the screen must stay as it is.
  useEffect(() => {
    const sub = AppState.addEventListener('change', (next) => setInForeground(next !== 'background'));
    return () => sub.remove();
  }, []);

  useEffect(() => {
    if (!native?.addListener) return;
    const subs = [
      native.addListener('onBleState', (ev) => onLinkEvent('ble', bleInfo(String(ev.state)), String(ev.state))),
      native.addListener('onTcpState', (ev) =>
        onLinkEvent('tcp', tcpInfo(String(ev.state), prefsRef.current.tcpHost), String(ev.state)),
      ),
      native.addListener('onLocationAuth', (ev) => {
        setLastEvent(ev?.error ? `GPS: ${ev.error}` : `Quyền vị trí: ${ev?.status}`);
        const problem = gpsAuthProblem(ev);
        if (problem) setNotice(problem);
      }),
      native.addListener('onBleReady', () => sessionRef.current?.flush()),
      native.addListener('onBleRxBytes', (ev) => sessionRef.current?.onRxBytes(base64ToBytes(ev.b64))),
      native.addListener('onTcpRxBytes', (ev) => sessionRef.current?.onRxBytes(base64ToBytes(ev.b64))),
      native.addListener('onLocationFix', (fix: NativeLocationFix) => {
        if (!demoRunningRef.current) onFix(fix);
      }),
    ];
    return () => subs.forEach((sub) => sub.remove());
  }, [native]);

  useEffect(() => {
    if (native && prefsRef.current.autoConnect && prefsRef.current.linkKind === 'ble') {
      connect();
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [native]);

  // Demo ride: 4 fixes per second along the real road, looping
  useEffect(() => {
    if (!demoRunning) return;
    demoRunningRef.current = true;
    const geom = new RouteGeometry(
      ++routeIdRef.current,
      DEMO_CHAIN.map(([la, lo]) => latLonToUnits(la, lo)),
      cosLat0Q15(21.06) / 32768.0,
      [{ sTurnM: 3650.0, type: MAN_RIGHT, exitOrMod: 0, street: 'CẦU THĂNG LONG' }],
    );
    routeDestRef.current = null;
    applyRoute({
      geom,
      durationS: geom.totalM / DEMO_SPEED_MPS,
      distanceM: geom.totalM,
      coords: DEMO_CHAIN,
      alleySteps: 0,
      roundaboutSteps: 0,
      demo: true,
    });

    let sM = 0.0;
    let lastMs = Date.now();
    const tick = () => {
      const now = Date.now();
      sM += DEMO_SPEED_MPS * Math.min(0.5, (now - lastMs) / 1000.0);
      lastMs = now;
      if (sM >= geom.totalM) {
        sM = 0.0;
        navMachine.setRoute(geom);
        routeWindowRef.current = null;
      }
      const [x, y, hdg] = geom.sampleAtS(sM);
      const [lat, lon] = unitsToLatLon(x, y);
      onFix({ tMs: now, lat, lon, speedMps: DEMO_SPEED_MPS, courseDeg: hdg, courseAccDeg: 5, hAccM: 5, gpsOk: true });
    };
    tick();
    const id = setInterval(tick, 250);
    return () => {
      clearInterval(id);
      demoRunningRef.current = false;
      applyRoute(null);
      // Demo positions must never be used as the rider's real position
      lastFixRef.current = null;
      lastEstRef.current = null;
      setLive(null);
    };
  }, [demoRunning]);

  const connect = () => {
    if (!native) {
      setNotice({ text: 'Bản này không có phần kết nối. Hãy cài app từ file .ipa lên iPhone.' });
      return;
    }
    const { linkKind, tcpHost, tcpPort } = prefsRef.current;
    const host = tcpHost.trim();
    const port = Number(tcpPort);
    if (linkKind === 'tcp' && (!host || !Number.isInteger(port) || port < 1 || port > 65535)) {
      setNotice({ text: 'Địa chỉ IP hoặc cổng chưa đúng. Sửa trong Cài đặt.' });
      return;
    }
    setNotice(null);
    setDevice('');
    sessionRef.current?.resetSession();
    wantLinkRef.current = true;
    linkLostAtRef.current = Date.now();
    setLink(linkKind === 'ble' ? bleInfo('5') : tcpInfo('preparing', host));
    syncGps();
    if (linkKind === 'ble') {
      setPrefs({ autoConnect: true });
      native.connectBle(null);
    } else {
      native.connectTcp(host, port);
    }
  };

  const disconnect = () => {
    wantLinkRef.current = false;
    setPrefs({ autoConnect: false });
    if (prefsRef.current.linkKind === 'ble') native?.disconnectBle();
    else native?.disconnectTcp();
    setLink(LINK_OFF);
    sessionRef.current?.resetSession();
    syncGps();
  };

  const switchLinkKind = (next: LinkKind) => {
    if (next === prefsRef.current.linkKind) return;
    disconnect();
    setPrefs({ linkKind: next });
  };

  const readLink = async (text: string) => {
    if (!text.trim()) return;
    const req = ++linkReqRef.current;
    setBusy('link');
    setNotice(null);
    try {
      const parsed = await resolveGoogleMapsLink(text);
      if (req !== linkReqRef.current) return;
      setDest(parsed);
      Keyboard.dismiss();
    } catch {
      if (req === linkReqRef.current) setNotice({ text: 'Không mở được link. Kiểm tra mạng rồi thử lại.' });
    } finally {
      if (req === linkReqRef.current) setBusy(null);
    }
  };

  const cancelRouteRequest = () => {
    routeReqRef.current += 1;
    fixWaitersRef.current = [];
    setBusy(null);
    syncGps();
  };

  const selectDestCoords = (lat: number, lon: number, label: string) => {
    // Drop whatever is still loading for the previous destination
    linkReqRef.current += 1;
    if (busy === 'route') cancelRouteRequest();
    setBusy(null);
    setDest({
      kind: 'exact_pin',
      lat,
      lon,
      addressQuery: label,
      needsUserConfirm: false,
      resolvedUrl: `${lat.toFixed(6)}, ${lon.toFixed(6)}`,
    });
    setSearchResults([]);
    setNotice(null);
    Keyboard.dismiss();
  };

  const toggleSavedPlace = (place: { name: string; lat: number; lon: number }) => {
    const existing = findSavedPlace(prefsRef.current.savedPlaces, place.lat, place.lon);
    if (existing) {
      setPrefs({ savedPlaces: removeSavedPlace(prefsRef.current.savedPlaces, existing.id) });
    } else {
      setPrefs({ savedPlaces: upsertSavedPlace(prefsRef.current.savedPlaces, place) });
    }
  };

  const confirmRemoveSaved = (place: SavedPlace) =>
    Alert.alert('Xóa điểm đã lưu?', place.name, [
      { text: 'Giữ lại', style: 'cancel' },
      {
        text: 'Xóa',
        style: 'destructive',
        onPress: () => setPrefs({ savedPlaces: removeSavedPlace(prefsRef.current.savedPlaces, place.id) }),
      },
    ]);

  const submitDestinationInput = async (raw: string) => {
    const kind = classifyDestinationInput(raw);
    if (kind === 'empty') return;
    if (kind === 'link_or_coords') {
      setSearchResults([]);
      await readLink(raw);
      return;
    }
    const req = ++linkReqRef.current;
    setBusy('link');
    setNotice(null);
    try {
      const refPt = lastFixRef.current?.gpsOk
        ? [lastFixRef.current.lat, lastFixRef.current.lon]
        : [21.0285, 105.8542];
      const list = await searchPlacesUnified({
        query: raw,
        nearLat: refPt[0],
        nearLon: refPt[1],
        provider: prefsRef.current.provider,
        goongKey: prefsRef.current.apiKeys.goong,
        nativeSearch: native?.searchPlaces,
      });
      if (req !== linkReqRef.current) return;
      setSearchResults(list);
      if (list.length === 0) {
        setNotice({ text: 'Không tìm thấy địa điểm. Thử nhấn "Chọn trên bản đồ" hoặc dán link Google Maps.' });
      }
      Keyboard.dismiss();
    } catch {
      if (req === linkReqRef.current) setNotice({ text: 'Lỗi tìm địa điểm. Kiểm tra mạng rồi thử lại.' });
    } finally {
      if (req === linkReqRef.current) setBusy(null);
    }
  };

  const selectInlineSuggestion = async (item: PlaceSuggestion) => {
    if (item.lat !== null && item.lon !== null) {
      selectDestCoords(item.lat, item.lon, item.title);
      return;
    }
    if (item.placeId && prefsRef.current.apiKeys.goong.trim()) {
      const req = ++linkReqRef.current;
      setBusy('link');
      try {
        const detail = await fetchGoongPlaceDetail(item.placeId, prefsRef.current.apiKeys.goong);
        if (req !== linkReqRef.current) return;
        if (detail) {
          selectDestCoords(detail.lat, detail.lon, detail.title || item.title);
        } else {
          setNotice({ text: 'Không lấy được tọa độ điểm này.' });
        }
      } catch {
        if (req === linkReqRef.current) setNotice({ text: 'Không lấy được chi tiết địa điểm.' });
      } finally {
        if (req === linkReqRef.current) setBusy(null);
      }
    }
  };

  const editLink = (text: string) => {
    const pasted = text.length - mapsLink.length > 8;
    setMapsLink(text);
    setDest(null);
    setSearchResults([]);
    linkReqRef.current += 1;
    if (busy === 'route') cancelRouteRequest();
    setBusy(null);
    if (pasted && classifyDestinationInput(text) === 'link_or_coords') void readLink(text);
  };

  const startRoute = async (overridePin?: MapPin, precomputedNorm?: NormalizedRoute) => {
    const lat = overridePin ? overridePin.lat : dest?.lat ?? null;
    const lon = overridePin ? overridePin.lon : dest?.lon ?? null;
    const label = overridePin ? overridePin.title : dest?.addressQuery ?? 'Điểm đến';
    if (lat === null || lon === null) return;
    if (
      !precomputedNorm &&
      providerNeedsApiKey(prefsRef.current.provider) &&
      !(prefsRef.current.apiKeys[prefsRef.current.provider] ?? '').trim()
    ) {
      setNotice(routeProblem(new Error('Missing key')));
      return;
    }
    const to: [number, number] = [lat, lon];
    const req = ++routeReqRef.current;
    setBusy('route');
    setNotice(null);
    try {
      const norm = precomputedNorm ?? (await requestRoute(await getFix(), to));
      if (req !== routeReqRef.current) return;
      routeDestRef.current = to;
      setPrefs({ recentDests: pushRecentDest(prefsRef.current.recentDests, { name: label, lat, lon }) });
      applyRoute(toActiveRoute(norm));
    } catch (err) {
      if (req === routeReqRef.current) setNotice(routeProblem(err));
    } finally {
      if (req === routeReqRef.current) {
        setBusy(null);
        syncGps(); // no route came back: let the GPS go
      }
    }
  };

  const stopRoute = () => {
    if (demoRunning) {
      setDemoRunning(false);
      return;
    }
    routeReqRef.current += 1;
    routeDestRef.current = null;
    lastSignSummaryRef.current = '';
    setLiveSignSummary('');
    applyRoute(null);
  };

  const setView = (patch: Partial<Pick<Prefs, 'theme' | 'zoomMode' | 'northUp'>>) => {
    setPrefs(patch);
    sendViewCfg();
  };

  const addPin = (signType: number, value: number, label: string) => {
    const fix = lastFixRef.current;
    if (demoRunning || !fix?.gpsOk || Date.now() - fix.tMs > 5000) {
      setNotice({ text: 'Chưa ghim được vì không có vị trí GPS mới.' });
      return;
    }
    const hdg = fix.courseDeg >= 0 ? fix.courseDeg : 0;
    pinStore.addSignPin(signType, value, fix.lat, fix.lon, hdg, label);
    signTracker.loadExtraJson({
      alerts: [{ lat: fix.lat, lon: fix.lon, sign_type: signType, value, heading_deg: hdg }],
    });
    setPrefs({ pins: pinStore.getSignPins() });
  };

  const undoPin = () => {
    const pin = pinStore.removeLastSignPin();
    if (!pin) return;
    const [x, y] = latLonToUnits(pin.lat, pin.lon);
    signTracker.removeAlert(pin.signType, x, y);
    setPrefs({ pins: pinStore.getSignPins() });
  };

  if (!inForeground || (!fontsReady && !fontsError)) {
    return <View style={[ui.grow, { backgroundColor: c.paper }]} />;
  }

  const providerName = PROVIDER_NAME[prefs.provider];
  const needsKey = providerNeedsApiKey(prefs.provider);
  const hasKey = !needsKey || (prefs.apiKeys[prefs.provider] ?? '').trim() !== '';
  const destText = dest ? destInfo(dest) : null;
  const destIsSaved =
    dest !== null && dest.lat !== null && dest.lon !== null &&
    findSavedPlace(prefs.savedPlaces, dest.lat, dest.lon) !== undefined;
  const canPin = !demoRunning && live?.fix.gpsOk === true;
  const userLoc: [number, number] | null = live?.fix.gpsOk ? [live.fix.lat, live.fix.lon] : null;
  const activeCurMan = route ? route.geom.activeManeuver(live?.sM ?? 0) : null;
  const lastPin = prefs.pins[prefs.pins.length - 1];
  const units = live ? latLonToUnits(live.fix.lat, live.fix.lon) : null;
  const linkColor = link.link === 'on' ? c.ok : link.problem ? c.danger : c.ink2;
  const openSettings = () => setSettingsOpen(true);
  const openIosSettings = () => void Linking.openSettings();

  return (
    <SafeAreaView style={[ui.grow, { backgroundColor: c.paper }]}>
      <StatusBar style="auto" />
      <ScrollView
        contentContainerStyle={st.page}
        keyboardShouldPersistTaps="handled"
        keyboardDismissMode="on-drag"
        automaticallyAdjustKeyboardInsets
      >
        <View style={ui.row}>
          <Txt kind="heading" style={ui.grow}>MotoNav</Txt>
          <IconButton icon="settings" label="Cài đặt" onPress={openSettings} />
        </View>

        <View style={[ui.row, st.linkRow, { borderColor: c.line }]}>
          <Icon name={prefs.linkKind === 'ble' ? 'bluetooth' : 'wifi'} color={linkColor} />
          <View style={ui.grow}>
            <Txt kind="strong">Màn hình trên xe</Txt>
            <Txt kind="small" color={linkColor}>{link.link === 'on' && device ? device : link.text}</Txt>
            {link.needsSettings ? (
              <Pressable accessibilityRole="button" hitSlop={8} onPress={openIosSettings}>
                <Txt kind="small" color={c.danger} style={ui.underline}>Mở cài đặt iPhone</Txt>
              </Pressable>
            ) : null}
          </View>
          {link.link === 'off' ? (
            <Button label="Kết nối" onPress={connect} />
          ) : (
            <Button label={link.link === 'on' ? 'Ngắt' : 'Huỷ'} onPress={disconnect} />
          )}
        </View>

        {notice ? (
          <Notice
            text={notice.text}
            action={notice.fix === 'api-key' ? 'Nhập API key' : notice.fix ? 'Mở cài đặt iPhone' : undefined}
            onAction={notice.fix === 'api-key' ? openSettings : openIosSettings}
            onClose={() => setNotice(null)}
          />
        ) : null}

        {route ? (
          <RidePanel
            route={route}
            live={live}
            signSummary={liveSignSummary}
            onOpenMap={() => setMapModal('ride')}
            onStop={stopRoute}
          />
        ) : (
          <View style={st.section}>
            <Txt kind="title">Hôm nay đi đâu?</Txt>
            <Card>
              <TextInput
                accessibilityLabel="Điểm đến"
                value={mapsLink}
                onChangeText={editLink}
                onSubmitEditing={() => void submitDestinationInput(mapsLink)}
                placeholder="Tìm địa điểm hoặc dán link Google Maps"
                placeholderTextColor={c.hint}
                autoCapitalize="none"
                autoCorrect={false}
                clearButtonMode="while-editing"
                returnKeyType="search"
                style={[st.destInput, { color: c.ink }]}
              />
              {searchResults.length > 0 ? (
                <View style={[st.searchBox, { borderColor: c.line }]}>
                  {searchResults.map((item) => (
                    <Pressable
                      key={item.id}
                      style={[st.searchRow, { borderColor: c.line }]}
                      onPress={() => void selectInlineSuggestion(item)}
                    >
                      <Icon name="place" size={20} color={c.accent} />
                      <View style={ui.grow}>
                        <Txt kind="strong" numberOfLines={1}>{item.title}</Txt>
                        {item.subtitle ? <Txt kind="small" numberOfLines={1}>{item.subtitle}</Txt> : null}
                      </View>
                    </Pressable>
                  ))}
                </View>
              ) : null}
              {destText ? (
                <>
                  <View style={[ui.row, st.destRow, { borderColor: c.line }]}>
                    <Icon name={destText.warn ? 'warning' : 'place'} color={destText.warn ? c.danger : c.accentText} />
                    <View style={ui.grow}>
                      <Txt kind="strong" numberOfLines={2}>{destText.title}</Txt>
                      <Txt kind="small">{destText.detail}</Txt>
                    </View>
                    {dest?.lat !== null && dest?.lon !== null && dest ? (
                      <IconButton
                        icon={destIsSaved ? 'star' : 'star-border'}
                        label={destIsSaved ? 'Bỏ lưu điểm đến' : 'Lưu điểm yêu thích'}
                        onPress={() =>
                          toggleSavedPlace({
                            name: destText.title,
                            lat: dest.lat!,
                            lon: dest.lon!,
                          })
                        }
                      />
                    ) : null}
                  </View>
                  {destText.usable ? (
                    <Button
                      kind="primary"
                      icon="navigation"
                      busy={busy === 'route'}
                      label={
                        busy === 'route'
                          ? live ? 'Đang tìm đường. Chạm để huỷ' : 'Đang chờ GPS. Chạm để huỷ'
                          : destText.warn ? 'Vẫn dẫn tới đây' : 'Bắt đầu dẫn đường'
                      }
                      onPress={busy === 'route' ? cancelRouteRequest : () => void startRoute()}
                    />
                  ) : null}
                </>
              ) : (
                <View style={ui.row}>
                  <Pressable accessibilityRole="button" onPress={openSettings} hitSlop={10} style={ui.grow}>
                    <Txt kind="small" color={hasKey ? c.ink2 : c.accentText} style={hasKey ? undefined : ui.underline}>
                      {hasKey ? `Tìm đường bằng ${providerName}` : `Nhập API key ${providerName}`}
                    </Txt>
                  </Pressable>
                  <IconButton
                    icon={busy === 'link' ? 'more-horiz' : 'search'}
                    label="Tìm hoặc đọc điểm đến"
                    filled
                    disabled={!mapsLink.trim() || busy === 'link'}
                    onPress={() => void submitDestinationInput(mapsLink)}
                  />
                </View>
              )}
              <Button icon="map" label={destText?.usable ? 'Xem điểm này trên bản đồ' : 'Chọn điểm đến trên bản đồ'} onPress={() => setMapModal('pick')} />
            </Card>

            {prefs.savedPlaces.length > 0 || prefs.recentDests.length > 0 ? (
              <ScrollView horizontal showsHorizontalScrollIndicator={false} contentContainerStyle={st.chipRow}>
                {prefs.savedPlaces.map((sp) => (
                  <Pressable
                    key={sp.id}
                    accessibilityRole="button"
                    style={[st.chip, { backgroundColor: c.card, borderColor: c.line }]}
                    onPress={() => selectDestCoords(sp.lat, sp.lon, sp.name)}
                    onLongPress={() => confirmRemoveSaved(sp)}
                  >
                    <Icon name="star" size={16} color={c.accentText} />
                    <Txt kind="small" color={c.ink} numberOfLines={1} style={st.chipTxt}>{sp.name}</Txt>
                  </Pressable>
                ))}
                {prefs.recentDests.map((rd, i) => (
                  <Pressable
                    key={`rec_${i}_${rd.lat}`}
                    accessibilityRole="button"
                    style={[st.chip, { backgroundColor: c.sunk, borderColor: c.line }]}
                    onPress={() => selectDestCoords(rd.lat, rd.lon, rd.name)}
                  >
                    <Icon name="history" size={16} color={c.ink2} />
                    <Txt kind="small" color={c.ink2} numberOfLines={1} style={st.chipTxt}>{rd.name}</Txt>
                  </Pressable>
                ))}
              </ScrollView>
            ) : null}
            {prefs.savedPlaces.length > 0 ? <Txt kind="small">Nhấn giữ điểm có ngôi sao để xóa.</Txt> : null}
          </View>
        )}

        <View style={st.section}>
          <Txt kind="heading">Ghim camera, biển cấm</Txt>
          <View style={ui.row}>
            <Button
              icon="traffic"
              label="Đèn đỏ"
              disabled={!canPin}
              style={st.pinBtn}
              onPress={() => addPin(SIGN_CAM_RED_LIGHT, 0, 'Camera đèn đỏ')}
            />
            <Button
              icon="speed"
              label="Tốc độ 50"
              disabled={!canPin}
              style={st.pinBtn}
              onPress={() => addPin(SIGN_CAM_SPEED, 50, 'Camera tốc độ 50')}
            />
            <Button
              icon="two-wheeler"
              label="Cấm xe máy"
              disabled={!canPin}
              style={st.pinBtn}
              onPress={() => addPin(SIGN_NO_MOTO_AHEAD, 0, 'Biển cấm xe máy')}
            />
          </View>
          <Txt kind="small">
            {canPin
              ? 'Chạm ngay tại chỗ có camera hoặc biển cấm. Lần sau đi qua, màn hình sẽ cảnh báo.'
              : demoRunning
                ? 'Đang chạy thử nên không ghim được.'
                : 'Cần có GPS: kết nối màn hình hoặc bắt đầu dẫn đường trước.'}
          </Txt>
          {lastPin ? (
            <View style={ui.row}>
              <Txt kind="small" style={ui.grow}>
                Đã ghim {prefs.pins.length}. Mới nhất: {lastPin.note}, {fmtClock(new Date(lastPin.createdAtIso))}
              </Txt>
              <IconButton icon="undo" label="Bỏ ghim mới nhất" onPress={undoPin} />
              <IconButton
                icon="ios-share"
                label="Xuất danh sách ghim"
                onPress={() => void Share.share({ message: pinStore.exportExtraSignsJson() }).catch(() => undefined)}
              />
            </View>
          ) : null}
        </View>

        <View style={st.section}>
          <Txt kind="heading">Hiển thị trên xe</Txt>
          <Card>
            <Segmented
              label="Kiểu màn hình"
              value={prefs.screenMode}
              options={[{ value: 1, label: 'Bản đồ' }, { value: 2, label: 'Mũi tên lớn' }]}
              onChange={(screenMode) => {
                setPrefs({ screenMode });
                sendTripClock(remainingM(navMachine.sPrevM), true);
              }}
            />
            <Segmented
              label="Nền"
              value={prefs.theme}
              options={[{ value: 0, label: 'Đêm' }, { value: 1, label: 'Nắng gắt' }]}
              onChange={(theme) => setView({ theme })}
            />
            <Segmented
              label="Hướng bản đồ"
              value={prefs.northUp}
              options={[{ value: 0, label: 'Theo đầu xe' }, { value: 1, label: 'Bắc ở trên' }]}
              onChange={(northUp) => setView({ northUp })}
            />
            <View style={ui.row}>
              <View style={ui.grow}>
                <Txt kind="small">Thu phóng</Txt>
                <Txt kind="strong">{prefs.zoomMode === 0 ? 'Tự động' : `Rộng ${ZOOM_WIDTH_M[prefs.zoomMode]} m`}</Txt>
              </View>
              {prefs.zoomMode !== 0 ? (
                <IconButton icon="autorenew" label="Về tự động" onPress={() => setView({ zoomMode: 0 })} />
              ) : null}
              <IconButton
                icon="remove"
                label="Thu nhỏ"
                disabled={prefs.zoomMode === 6}
                onPress={() => setView({ zoomMode: stepZoom(prefs.zoomMode, 'out') })}
              />
              <IconButton
                icon="add"
                label="Phóng to"
                disabled={prefs.zoomMode === 1}
                onPress={() => setView({ zoomMode: stepZoom(prefs.zoomMode, 'in') })}
              />
            </View>
          </Card>
        </View>
      </ScrollView>

      <Modal
        visible={settingsOpen}
        animationType="slide"
        presentationStyle="pageSheet"
        onRequestClose={() => setSettingsOpen(false)}
      >
        <SafeAreaView style={[ui.grow, { backgroundColor: c.paper }]}>
          <ScrollView
            contentContainerStyle={st.page}
            keyboardShouldPersistTaps="handled"
            automaticallyAdjustKeyboardInsets
          >
            <View style={ui.row}>
              <Txt kind="title" style={ui.grow}>Cài đặt</Txt>
              <Button label="Xong" onPress={() => setSettingsOpen(false)} />
            </View>

            <View style={st.section}>
              <Txt kind="heading">Tìm đường</Txt>
              <Segmented
                label="Dịch vụ"
                value={prefs.provider}
                options={[
                  { value: 'valhalla', label: 'OSM miễn phí' },
                  { value: 'google', label: 'Google' },
                  { value: 'goong', label: 'Goong' },
                ]}
                onChange={(provider) => setPrefs({ provider })}
              />
              {needsKey ? (
                <>
                  <Field
                    label={`API key ${providerName}`}
                    value={prefs.apiKeys[prefs.provider]}
                    onChangeText={(key) => setPrefs({ apiKeys: { ...prefs.apiKeys, [prefs.provider]: key } })}
                    placeholder="Dán key vào đây"
                    secureTextEntry
                  />
                  <Txt kind="small">Key được lưu trên máy này, chỉ gửi tới {providerName} khi tìm đường.</Txt>
                </>
              ) : (
                <Txt kind="small">
                  Dùng máy chủ Valhalla OpenStreetMap công cộng (chế độ xe máy, không cần API key, không có báo kẹt xe).
                </Txt>
              )}
            </View>

            <View style={st.section}>
              <Txt kind="heading">Kết nối màn hình</Txt>
              <Segmented
                label="Cách kết nối"
                value={prefs.linkKind}
                options={[{ value: 'ble', label: 'Bluetooth (xe)' }, { value: 'tcp', label: 'Wi-Fi (giả lập)' }]}
                onChange={switchLinkKind}
              />
              {prefs.linkKind === 'tcp' ? (
                <View style={ui.row}>
                  <Field
                    style={st.host}
                    label="Địa chỉ IP của PC"
                    value={prefs.tcpHost}
                    onChangeText={(tcpHost) => setPrefs({ tcpHost })}
                    keyboardType="numbers-and-punctuation"
                  />
                  <Field
                    style={ui.grow}
                    label="Cổng"
                    value={prefs.tcpPort}
                    onChangeText={(tcpPort) => setPrefs({ tcpPort })}
                    keyboardType="number-pad"
                  />
                </View>
              ) : (
                <View style={st.section}>
                  <Button
                    icon="bluetooth-disabled"
                    label="Quên màn hình đang lưu"
                    onPress={() => {
                      disconnect();
                      native?.forgetBle();
                    }}
                  />
                  <Txt kind="small">
                    Bấm khi bạn thay mạch mới. Lần kết nối sau app sẽ tìm màn hình lại từ đầu.
                  </Txt>
                </View>
              )}
              <Button
                icon="system-update"
                label="Cập nhật firmware (OTA Wi-Fi)"
                disabled={link.link !== 'on'}
                onPress={() =>
                  Alert.alert(
                    'Chuyển màn hình sang chế độ nạp OTA?',
                    'ESP32 sẽ tạm ngắt Bluetooth và phát Wi-Fi "MotoNav-OTA" (mật khẩu 12345678). Mở http://192.168.4.1 để chọn file firmware.bin.',
                    [
                      { text: 'Huỷ', style: 'cancel' },
                      {
                        text: 'Bật OTA',
                        onPress: () => {
                          const now = new Date();
                          sessionRef.current?.sendTripClock({
                            remDistM: 0,
                            etaMin: 0,
                            nowMin: now.getHours() * 60 + now.getMinutes(),
                            phoneBat: 255,
                            screenMode: 0xfe,
                          });
                          setSettingsOpen(false);
                          setNotice({
                            text: 'Đã gửi lệnh OTA. Kết nối Wi-Fi "MotoNav-OTA" (MK: 12345678) rồi mở http://192.168.4.1',
                          });
                        },
                      },
                    ],
                  )
                }
              />
            </View>

            <View style={st.section}>
              <Txt kind="heading">GPS</Txt>
              <Segmented
                label="Kiểu bám đường"
                value={prefs.activityMode}
                options={[
                  { value: 'otherNavigation', label: 'Xe máy, ngõ nhỏ' },
                  { value: 'automotiveNavigation', label: 'Ô tô, đường lớn' },
                ]}
                onChange={(activityMode) => {
                  setPrefs({ activityMode });
                  native?.setActivityMode(activityMode);
                }}
              />
              <Txt kind="small">Chọn ô tô thì iOS có thể kéo vị trí ra đường lớn khi bạn đang ở trong ngõ.</Txt>
            </View>

            <View style={st.section}>
              <Txt kind="heading">Chạy thử</Txt>
              <Txt kind="small">Giả lập một chuyến 50 km/h trên đường Phạm Văn Đồng để kiểm tra màn hình.</Txt>
              <Button
                icon={demoRunning ? 'stop' : 'play-arrow'}
                label={demoRunning ? 'Dừng chạy thử' : 'Bắt đầu chạy thử'}
                disabled={!demoRunning && (route !== null || busy === 'route')}
                onPress={() => {
                  setDemoRunning(!demoRunning);
                  setSettingsOpen(false);
                }}
              />
              {route && !demoRunning ? <Txt kind="small">Hãy kết thúc dẫn đường trước khi chạy thử.</Txt> : null}
            </View>

            <View style={st.section}>
              <Txt kind="heading">Dữ liệu Hà Nội (làn & camera)</Txt>
              <Txt kind="small">Đang dùng: {dataSummary}</Txt>
              <Field
                label="URL gói cập nhật (hanoi_live_pack.json)"
                value={prefs.dataSyncUrl}
                onChangeText={(dataSyncUrl) => setPrefs({ dataSyncUrl })}
                placeholder="http://192.168.100.51:8090/hanoi_live_pack.json"
                autoCapitalize="none"
                autoCorrect={false}
              />
              <Button
                icon="sync"
                label="Cập nhật dữ liệu không cần build lại"
                busy={syncBusy}
                onPress={() => void syncLiveData()}
              />
              {hasLivePack ? (
                <Button icon="restore" label="Quay về dữ liệu gốc trong app" onPress={resetLiveData} />
              ) : null}
              {syncMsg ? <Txt kind="small">{syncMsg}</Txt> : null}
            </View>

            <View style={st.section}>
              <Txt kind="heading">Thông số kỹ thuật</Txt>
              <Stat name="Bản đồ offline" value={mapSummary} />
              <Stat name="Ô bản đồ đã gửi" value={String(tilesSent)} />
              <Stat
                name="Trễ vị trí lớn nhất"
                value={maxGapMs ? `${(maxGapMs / 1000).toFixed(1).replace('.', ',')} giây` : 'Chưa có'}
              />
              <Stat
                name="Vị trí"
                value={live ? `${live.fix.lat.toFixed(5)}, ${live.fix.lon.toFixed(5)} (±${Math.round(live.fix.hAccM)} m)` : 'Chưa có'}
              />
              <Stat name="Ô hiện tại" value={units ? `${tileIndexOf(units[0])}, ${tileIndexOf(units[1])}` : 'Chưa có'} />
              <Stat name="Sự kiện gần nhất" value={lastEvent} />
            </View>

            <View style={st.section}>
              <Txt kind="heading">Nguồn dữ liệu</Txt>
              <Txt kind="small">
                Bản đồ &amp; dẫn đường: © OpenStreetMap contributors, giấy phép ODbL; định tuyến Valhalla (FOSSGIS)
              </Txt>
              <Txt kind="small">Biển báo: Mapillary, giấy phép CC BY-SA 4.0 (mapillary.com)</Txt>
            </View>
          </ScrollView>
        </SafeAreaView>
      </Modal>

      <MapModal
        visible={mapModal !== null}
        inForeground={inForeground}
        mode={mapModal ?? 'pick'}
        initialPin={
          dest?.lat !== null && dest?.lon !== null && dest !== null
            ? { lat: dest.lat!, lon: dest.lon!, title: destText?.title ?? 'Điểm đến' }
            : null
        }
        userLocation={userLoc}
        activeRoute={
          route
            ? {
                coords: route.coords,
                distanceM: route.distanceM,
                durationS: route.durationS,
                alleySteps: route.alleySteps,
                roundaboutSteps: route.roundaboutSteps,
                turnText: activeCurMan ? `${fmtDist(Math.max(0, activeCurMan.sTurnM - (live?.sM ?? 0)))} · ${activeCurMan.street}` : undefined,
              }
            : null
        }
        provider={prefs.provider}
        goongKey={prefs.apiKeys.goong}
        hasRoutingKey={hasKey}
        native={native}
        alerts={signTracker.alerts}
        savedPlaces={prefs.savedPlaces}
        locate={getFix}
        onToggleSave={toggleSavedPlace}
        onPreviewRoute={async (lat, lon) => requestRoute(await getFix(), [lat, lon])}
        onPickOnly={(picked) => {
          selectDestCoords(picked.lat, picked.lon, picked.title);
          setMapModal(null);
        }}
        onPickAndStart={(picked, precomputed) => {
          selectDestCoords(picked.lat, picked.lon, picked.title);
          setMapModal(null);
          void startRoute(picked, precomputed);
        }}
        onClose={() => setMapModal(null)}
      />
    </SafeAreaView>
  );
}

function Stat({ name, value }: { name: string; value: string }) {
  const c = useColors();
  return (
    <View accessible style={[st.stat, { borderColor: c.line }]}>
      <Txt kind="small" style={ui.grow}>{name}</Txt>
      <Txt kind="small" color={c.ink} selectable style={st.statValue}>{value}</Txt>
    </View>
  );
}

function RidePanel({
  route,
  live,
  signSummary,
  onOpenMap,
  onStop,
}: {
  route: ActiveRoute;
  live: Live | null;
  signSummary: string;
  onOpenMap: () => void;
  onStop: () => void;
}) {
  const { geom, durationS, demo } = route;
  const sM = live?.sM ?? 0;
  const cur = geom.activeManeuver(sM);
  const nxt = geom.nextManeuver(sM);
  const toTurnM = Math.max(0, cur.sTurnM - sM);
  const remM = Math.max(0, geom.totalM - sM);
  const arrived = live !== null && cur.type === MAN_ARRIVE && remM <= 30;
  const eta = new Date(Date.now() + minutesLeft(durationS, geom.totalM, remM) * 60000);
  const warning = !live?.fix.gpsOk
    ? 'Đang chờ GPS'
    : live.est.offRoute
      ? 'Lệch tuyến, đang tính lại đường'
      : null;

  return (
    <View style={[st.ride, { backgroundColor: RIDE.bg }]}>
      {warning ? (
        <View style={ui.row}>
          <Icon name="warning" size={20} color={RIDE.accent} />
          <Txt kind="strong" color={RIDE.accent} style={ui.grow}>{warning}</Txt>
        </View>
      ) : null}

      <View style={ui.row}>
        <Icon name={maneuverIcon(cur.type)} size={72} color={RIDE.accent} />
        <View style={ui.grow}>
          <Txt kind="title" color={RIDE.ink} numberOfLines={1} adjustsFontSizeToFit style={st.turnDist}>
            {arrived ? 'Đã tới nơi' : toTurnM < 10 ? 'Ngay đây' : fmtDist(toTurnM)}
          </Txt>
          <Txt kind="strong" color={RIDE.ink} numberOfLines={3}>{cur.street}</Txt>
        </View>
      </View>

      {nxt ? (
        <View style={ui.row}>
          <Icon name={maneuverIcon(nxt.type)} color={RIDE.ink2} />
          <Txt kind="small" color={RIDE.ink2} numberOfLines={1} style={ui.grow}>Sau đó: {nxt.street}</Txt>
        </View>
      ) : null}

      <View style={[st.rideStats, { borderColor: RIDE.line }]}>
        {[
          ['Còn lại', fmtDist(remM)],
          ['Tới lúc', fmtClock(eta)],
          ['Tốc độ', `${Math.round((live?.est.speedMps ?? 0) * 3.6)} km/h`],
        ].map(([name, value]) => (
          <View key={name} accessible style={ui.grow}>
            <Txt kind="small" color={RIDE.ink2}>{name}</Txt>
            <Txt kind="strong" color={RIDE.ink} numberOfLines={1} adjustsFontSizeToFit>{value}</Txt>
          </View>
        ))}
      </View>

      {signSummary ? (
        <View style={[ui.row, st.signPill, { borderColor: RIDE.line }]}>
          <Icon name="warning" size={18} color={RIDE.accent} />
          <Txt kind="small" color={RIDE.ink} numberOfLines={1} style={ui.grow}>{signSummary}</Txt>
        </View>
      ) : null}

      <View style={ui.row}>
        <Button kind="ride" icon="map" label="Xem bản đồ" onPress={onOpenMap} />
        <Button
          kind="ride"
          icon="stop"
          style={ui.grow}
          label={demo ? 'Dừng thử' : 'Kết thúc'}
          onPress={onStop}
        />
      </View>
    </View>
  );
}

const st = StyleSheet.create({
  page: { padding: 20, paddingBottom: 48, gap: 28 },
  section: { gap: 14 },
  linkRow: { borderTopWidth: 1, borderBottomWidth: 1, paddingVertical: 14, marginTop: -12 },
  destInput: { fontSize: 17, minHeight: 44, padding: 0 },
  destRow: { borderTopWidth: 1, paddingTop: 16, alignItems: 'flex-start' },
  searchBox: { borderTopWidth: 1 },
  searchRow: {
    flexDirection: 'row',
    alignItems: 'center',
    gap: 10,
    paddingVertical: 10,
    borderBottomWidth: StyleSheet.hairlineWidth,
  },
  chipRow: { gap: 8, paddingVertical: 2 },
  chip: {
    flexDirection: 'row',
    alignItems: 'center',
    gap: 6,
    paddingHorizontal: 12,
    paddingVertical: 8,
    borderRadius: 999,
    borderWidth: 1,
    maxWidth: 190,
  },
  chipTxt: { flexShrink: 1 },
  signPill: { borderTopWidth: 1, paddingTop: 12 },
  pinBtn: { flex: 1, minHeight: 72, paddingHorizontal: 6, flexDirection: 'column', gap: 4 },
  host: { flex: 2, minWidth: 0 },
  stat: { flexDirection: 'row', gap: 16, borderBottomWidth: 1, paddingBottom: 12 },
  statValue: { flexShrink: 1, textAlign: 'right', maxWidth: '62%' },
  ride: { borderRadius: 24, padding: 20, gap: 18 },
  turnDist: { fontSize: 46, lineHeight: 54 },
  rideStats: { flexDirection: 'row', gap: 12, borderTopWidth: 1, paddingTop: 16 },
});
