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

import {
  HeadingSnapStateMachine,
  RouteGeometry,
  estimateToPoseMsg,
} from './src/nav_engine.ts';
import {
  base64ToBytes,
  bytesToBase64,
  loadNativeModule,
  type ActivityMode,
  type NativeLocationFix,
} from './src/native_bridge.ts';
import {
  SIGN_CAM_RED_LIGHT,
  SIGN_CAM_SPEED,
  cosLat0Q15,
  latLonToUnits,
} from './src/protocol_v2.ts';
import {
  fetchGoongRoute,
  fetchGoogleRoute,
  resolveGoogleMapsLink,
  toRouteGeometry,
  type ParsedGoogleMapsLink,
  type RoutingProvider,
} from './src/route_adapter.ts';
import { TrafficSignTracker, UserPinStore } from './src/signs_lanes.ts';
import { MotoNavSession, type TransportLink } from './src/transport.ts';

type LinkKind = 'ble' | 'tcp';

export default function App() {
  const native = useRef(loadNativeModule()).current;
  const navMachine = useRef(new HeadingSnapStateMachine()).current;
  const signTracker = useRef(new TrafficSignTracker()).current;
  const pinStore = useRef(new UserPinStore()).current;

  const [inForeground, setInForeground] = useState(AppState.currentState === 'active');
  const [linkKind, setLinkKind] = useState<LinkKind>('tcp');
  const [tcpHost, setTcpHost] = useState('192.168.1.100');
  const [tcpPort, setTcpPort] = useState('9021');
  const [connected, setConnected] = useState(false);

  const [provider, setProvider] = useState<RoutingProvider>('goong');
  const [activityMode, setActivityMode] = useState<ActivityMode>('otherNavigation');
  const [apiKey, setApiKey] = useState('');
  const [mapsLink, setMapsLink] = useState('');
  const [parsedDest, setParsedDest] = useState<ParsedGoogleMapsLink | null>(null);

  const [theme, setTheme] = useState<0 | 1>(0);
  const [zoomMode, setZoomMode] = useState<number>(0); // 0=Auto, 1..6=Manual
  const [northUp, setNorthUp] = useState<number>(0);

  const [lastFix, setLastFix] = useState<NativeLocationFix | null>(null);
  const [maxPoseGapMs, setMaxPoseGapMs] = useState(0);
  const [pinCount, setPinCount] = useState(0);
  const [statusLog, setStatusLog] = useState('Sẵn sàng (Native: ' + (native ? 'OK' : 'JS-only') + ')');

  const routeRef = useRef<RouteGeometry | null>(null);
  const lastPoseTsRef = useRef<number>(0);
  const routeIdRef = useRef<number>(1);
  const sessionRef = useRef<MotoNavSession | null>(null);

  // Build transport bridge wrapping native BLE or TCP NWConnection
  useEffect(() => {
    const bridgeLink: TransportLink = {
      name: linkKind.toUpperCase(),
      isConnected: () => connected,
      maxWriteLen: () => (linkKind === 'ble' ? native?.bleMaxWriteLen() ?? 20 : 244),
      canSendWriteWithoutResponse: () => (linkKind === 'ble' ? native?.bleCanWrite() ?? false : true),
      write: (bytes: Uint8Array) => {
        if (!native) return;
        const b64 = bytesToBase64(bytes);
        if (linkKind === 'ble') native.bleWriteBase64(b64);
        else native.tcpWriteBase64(b64);
      },
    };
    const sess = new MotoNavSession(bridgeLink, {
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
    sessionRef.current = sess;
    const pollId = setInterval(() => sess.poll(Date.now()), 250);
    return () => clearInterval(pollId);
  }, [linkKind, connected, native]);

  // AppState discipline: release preview UI immediately when entering background (<40 MB budget)
  useEffect(() => {
    const sub = AppState.addEventListener('change', (next) => {
      setInForeground(next === 'active');
    });
    return () => sub.remove();
  }, []);

  // Subscribe to native events (GPS + BLE + TCP)
  useEffect(() => {
    if (!native?.addListener) return;
    const subs = [
      native.addListener('onBleState', (ev) => {
        if (ev.state === 'connected') setConnected(true);
        else if (ev.state === 'reconnecting') setConnected(false);
        setStatusLog(`BLE: ${ev.state}`);
      }),
      native.addListener('onTcpState', (ev) => {
        setConnected(String(ev.state).includes('ready'));
        setStatusLog(`TCP: ${ev.state}`);
      }),
      native.addListener('onBleReady', () => sessionRef.current?.flush()),
      native.addListener('onBleRxBytes', (ev) => {
        sessionRef.current?.onRxBytes(base64ToBytes(ev.b64));
      }),
      native.addListener('onTcpRxBytes', (ev) => {
        sessionRef.current?.onRxBytes(base64ToBytes(ev.b64));
      }),
      native.addListener('onLocationFix', (fix: NativeLocationFix) => {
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
        if (!sess) return;
        sess.sendPose(
          estimateToPoseMsg(est, now & 0xffff, 0, Math.round(fix.hAccM), routeRef.current !== null, false),
        );

        const route = routeRef.current;
        if (route) {
          // Stream tiles along 600 m corridor on demand
          if (native) {
            for (const [tx, ty] of route.tilesAlongCorridor(est.sM ?? 0, 600, 150)) {
              if (!sess.hasTileSent(tx, ty)) {
                const b64 = native.getMnavTileBase64(tx, ty);
                if (b64) sess.sendRawTile(tx, ty, base64ToBytes(b64), false, now);
              }
            }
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
        }
      }),
    ];
    return () => subs.forEach((s) => s.remove());
  }, [native, navMachine, signTracker]);

  const toggleConnection = () => {
    if (!native) {
      setStatusLog('Cần Expo Dev Client trên iPhone để mở BLE / TCP / GPS nền.');
      return;
    }
    native.startLocation(activityMode);
    if (linkKind === 'ble') {
      if (connected) native.disconnectBle();
      else native.connectBle(null);
    } else {
      if (connected) native.disconnectTcp();
      else native.connectTcp(tcpHost.trim(), parseInt(tcpPort, 10) || 9021);
    }
    sessionRef.current?.sendHello({
      protoVer: 2,
      flags: 0x01,
      cosLat0Q15: cosLat0Q15(lastFix?.lat ?? 21.0285),
      phoneMonotonicMs: Date.now() >>> 0,
      datasetVer: 20261217,
    });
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
      sessionRef.current?.sendRouteChunk({ routeId: rid, s0Dm: 0, pts: geom.ptsU.slice(0, 200) });
      const firstMan = geom.maneuvers[0];
      if (firstMan) {
        sessionRef.current?.sendManeuver({
          routeId: rid,
          sTurnDm: Math.round(firstMan.sTurnM * 10),
          type: firstMan.type,
          exitOrMod: firstMan.exitOrMod,
          sNextDm: 0,
          nextType: 0,
          street: firstMan.street,
        });
      }
      setStatusLog(`Tuyến ${provider.toUpperCase()} (${Math.round(geom.totalM)} m, ${norm.alleySteps} bước hẻm)`);
    } catch (err: any) {
      setStatusLog(`Lỗi tìm đường: ${err?.message || err}`);
    }
  };

  const applyViewCfg = (nextZoom: number, nextTheme: 0 | 1, nextRot: number) => {
    setZoomMode(nextZoom);
    setTheme(nextTheme);
    setNorthUp(nextRot);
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
    setPinCount(pinStore.getSignPins().length);
    setStatusLog(`Đã ghim ${label} @ ${lat.toFixed(5)}, ${lon.toFixed(5)}`);
  };

  if (!inForeground) {
    // Minimal tree while running locked in pocket (<40 MB jetsam budget)
    return <View style={styles.bgContainer} />;
  }

  return (
    <SafeAreaView style={styles.container}>
      <StatusBar style="light" />
      <ScrollView contentContainerStyle={styles.scroll}>
        <Text style={styles.title}>MotoNav v2.1 Companion</Text>
        <Text style={styles.sub}>{statusLog}</Text>

        <View style={styles.card}>
          <Text style={styles.label}>Kết nối & GPS nền</Text>
          <View style={styles.row}>
            <Pressable style={[styles.chip, linkKind === 'tcp' && styles.chipOn]} onPress={() => setLinkKind('tcp')}>
              <Text style={styles.chipTxt}>TCP LAN</Text>
            </Pressable>
            <Pressable style={[styles.chip, linkKind === 'ble' && styles.chipOn]} onPress={() => setLinkKind('ble')}>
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
              <Text style={styles.chipTxt}>{activityMode === 'otherNavigation' ? 'Mode: OtherNav' : 'Mode: AutoNav'}</Text>
            </Pressable>
          </View>
          {linkKind === 'tcp' && (
            <View style={styles.row}>
              <TextInput style={[styles.input, { flex: 2 }]} value={tcpHost} onChangeText={setTcpHost} placeholder="IP Windows" placeholderTextColor="#667" />
              <TextInput style={[styles.input, { flex: 1 }]} value={tcpPort} onChangeText={setTcpPort} placeholder="9021" placeholderTextColor="#667" />
            </View>
          )}
          <Pressable style={[styles.btn, connected && styles.btnWarn]} onPress={toggleConnection}>
            <Text style={styles.btnTxt}>{connected ? 'Ngắt kết nối' : 'Bắt đầu GPS nền & Kết nối'}</Text>
          </Pressable>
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
            GPS: {lastFix ? `${lastFix.lat.toFixed(5)}, ${lastFix.lon.toFixed(5)} (${Math.round(lastFix.speedMps * 3.6)} km/h)` : 'Chưa có fix'} | Max gap: {maxPoseGapMs} ms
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
