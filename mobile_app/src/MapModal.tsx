/**
 * Interactive Apple MapKit modal for picking destinations, searching places,
 * previewing Goong/Google routes, and inspecting the active ride on demand.
 * Unmounts MKMapView completely whenever hidden or backgrounded (< 40 MB RAM budget).
 */

import React, { useEffect, useMemo, useRef, useState } from 'react';
import {
  ActivityIndicator,
  Keyboard,
  Modal,
  Pressable,
  SafeAreaView,
  ScrollView,
  StyleSheet,
  TextInput,
  View,
} from 'react-native';

import { fmtDist } from './labels.ts';
import { loadNativeMapView, type MotoNavNativeInterface } from './native_bridge.ts';
import {
  encodeRouteCoordsForMap,
  fetchGoongPlaceDetail,
  fetchGoongReverseGeocode,
  searchPlacesUnified,
  selectNearbyAlertsForMap,
  type PlaceSuggestion,
  type SavedPlace,
} from './place_search.ts';
import type { NormalizedRoute, RoutingProvider } from './route_adapter.ts';
import type { SignAlertEntry } from './signs_lanes.ts';
import { Button, Icon, IconButton, Txt, s as ui, useColors } from './ui';

const DEFAULT_HANOI: [number, number] = [21.0285, 105.8542];

export interface MapPin {
  lat: number;
  lon: number;
  title: string;
}

export interface MapRoutePreview {
  coords: Array<[number, number]>;
  distanceM: number;
  durationS: number;
  alleySteps: number;
  roundaboutSteps: number;
  turnText?: string;
}

interface MapModalProps {
  visible: boolean;
  inForeground: boolean;
  mode: 'pick' | 'ride';
  initialPin: MapPin | null;
  userLocation: [number, number] | null;
  activeRoute: MapRoutePreview | null;
  provider: RoutingProvider;
  goongKey: string;
  hasRoutingKey: boolean;
  native: MotoNavNativeInterface | null;
  alerts: SignAlertEntry[];
  savedPlaces: SavedPlace[];
  onToggleSave: (place: { name: string; lat: number; lon: number }) => void;
  onPreviewRoute: (lat: number, lon: number) => Promise<NormalizedRoute>;
  onPickAndStart: (pin: MapPin, precomputedNorm?: NormalizedRoute) => void;
  onPickOnly: (pin: MapPin) => void;
  onClose: () => void;
}

export function MapModal({
  visible,
  inForeground,
  mode,
  initialPin,
  userLocation,
  activeRoute,
  provider,
  goongKey,
  hasRoutingKey,
  native,
  alerts,
  savedPlaces,
  onToggleSave,
  onPreviewRoute,
  onPickAndStart,
  onPickOnly,
  onClose,
}: MapModalProps) {
  const c = useColors();
  const NativeMapView = useMemo(() => loadNativeMapView(), []);

  const [pin, setPin] = useState<MapPin | null>(null);
  const [center, setCenter] = useState<[number, number]>(DEFAULT_HANOI);
  const [focusSeq, setFocusSeq] = useState(0);
  const [query, setQuery] = useState('');
  const [results, setResults] = useState<PlaceSuggestion[]>([]);
  const [searching, setSearching] = useState(false);
  const [previewNorm, setPreviewNorm] = useState<NormalizedRoute | null>(null);
  const [previewBusy, setPreviewBusy] = useState(false);
  const [errMsg, setErrMsg] = useState('');
  const revReqRef = useRef(0);

  // Reset modal state every time it opens
  useEffect(() => {
    if (!visible) {
      setResults([]);
      setErrMsg('');
      setPreviewNorm(null);
      return;
    }
    if (mode === 'pick') {
      const startPin = initialPin;
      setPin(startPin);
      setQuery('');
      setResults([]);
      setErrMsg('');
      setPreviewNorm(null);
      const nextCenter: [number, number] = startPin
        ? [startPin.lat, startPin.lon]
        : userLocation ?? DEFAULT_HANOI;
      setCenter(nextCenter);
      setFocusSeq((n) => n + 1);
    } else {
      setPin(initialPin);
      setCenter(userLocation ?? initialPin ? [initialPin?.lat ?? userLocation![0], initialPin?.lon ?? userLocation![1]] : DEFAULT_HANOI);
      setFocusSeq((n) => n + 1);
    }
  }, [visible, mode, initialPin?.lat, initialPin?.lon]); // eslint-disable-line react-hooks/exhaustive-deps

  const alertCenter = pin ? [pin.lat, pin.lon] : userLocation ?? center;
  const alertsJson = useMemo(() => {
    if (!visible) return '';
    return selectNearbyAlertsForMap(alerts, alertCenter[0], alertCenter[1], 3000, 50);
  }, [visible, alerts, alertCenter[0], alertCenter[1]]);

  const routeCoordsJson = useMemo(() => {
    if (!visible) return '';
    if (mode === 'ride' && activeRoute) {
      return encodeRouteCoordsForMap(activeRoute.coords, 400);
    }
    if (mode === 'pick' && previewNorm) {
      return encodeRouteCoordsForMap(previewNorm.coords, 400);
    }
    return '';
  }, [visible, mode, activeRoute, previewNorm]);

  const isSaved = useMemo(() => {
    if (!pin) return false;
    return savedPlaces.some(
      (s) => Math.abs(s.lat - pin.lat) < 0.00035 && Math.abs(s.lon - pin.lon) < 0.00035,
    );
  }, [pin, savedPlaces]);

  const doSearch = async () => {
    const q = query.trim();
    if (!q) return;
    Keyboard.dismiss();
    setSearching(true);
    setErrMsg('');
    try {
      const refPt = userLocation ?? center;
      const list = await searchPlacesUnified({
        query: q,
        nearLat: refPt[0],
        nearLon: refPt[1],
        provider,
        goongKey,
        nativeSearch: native?.searchPlaces,
      });
      setResults(list);
      if (list.length === 0) setErrMsg('Không tìm thấy địa điểm phù hợp.');
    } catch {
      setErrMsg('Lỗi tìm địa điểm. Kiểm tra mạng rồi thử lại.');
    } finally {
      setSearching(false);
    }
  };

  const selectSuggestion = async (item: PlaceSuggestion) => {
    Keyboard.dismiss();
    setResults([]);
    setErrMsg('');
    setPreviewNorm(null);
    if (item.lat !== null && item.lon !== null) {
      const picked: MapPin = { lat: item.lat, lon: item.lon, title: item.title };
      setPin(picked);
      setCenter([picked.lat, picked.lon]);
      setFocusSeq((n) => n + 1);
      return;
    }
    if (item.placeId && goongKey.trim()) {
      setSearching(true);
      try {
        const detail = await fetchGoongPlaceDetail(item.placeId, goongKey);
        if (detail) {
          const picked: MapPin = { lat: detail.lat, lon: detail.lon, title: detail.title || item.title };
          setPin(picked);
          setCenter([picked.lat, picked.lon]);
          setFocusSeq((n) => n + 1);
        } else {
          setErrMsg('Không lấy được tọa độ điểm này.');
        }
      } catch {
        setErrMsg('Không lấy được chi tiết địa điểm.');
      } finally {
        setSearching(false);
      }
    }
  };

  const handleMapTap = (lat: number, lon: number) => {
    if (mode !== 'pick') return;
    Keyboard.dismiss();
    setResults([]);
    setErrMsg('');
    setPreviewNorm(null);
    const req = ++revReqRef.current;
    setPin({ lat, lon, title: 'Điểm đã chạm' });
    const resolveAddr = async () => {
      let addr = '';
      if (goongKey.trim()) {
        addr = await fetchGoongReverseGeocode(lat, lon, goongKey).catch(() => '');
      }
      if (!addr && native?.reverseGeocode) {
        addr = await native.reverseGeocode(lat, lon).catch(() => '');
      }
      if (addr && req === revReqRef.current) {
        setPin({ lat, lon, title: addr });
      }
    };
    void resolveAddr();
  };

  const handlePreview = async () => {
    if (!pin) return;
    setPreviewBusy(true);
    setErrMsg('');
    try {
      const norm = await onPreviewRoute(pin.lat, pin.lon);
      setPreviewNorm(norm);
    } catch (err: any) {
      const msg = String(err?.message || err);
      setErrMsg(msg === 'NO_GPS' ? 'Chưa có vị trí GPS hiện tại để tính tuyến.' : `Không tính được tuyến: ${msg}`);
    } finally {
      setPreviewBusy(false);
    }
  };

  const recenterUser = () => {
    if (!userLocation) {
      setErrMsg('Chưa bắt được GPS hiện tại.');
      return;
    }
    setCenter(userLocation);
    setFocusSeq((n) => n + 1);
  };

  const routeSummary = mode === 'ride' ? activeRoute : previewNorm;

  return (
    <Modal visible={visible} animationType="slide" onRequestClose={onClose}>
      <SafeAreaView style={[ui.grow, { backgroundColor: c.paper }]}>
        <View style={ui.grow}>
          {visible && inForeground && NativeMapView ? (
            <NativeMapView
              style={StyleSheet.absoluteFill}
              centerLat={center[0]}
              centerLon={center[1]}
              focusSeq={focusSeq}
              pinLat={pin ? pin.lat : 999}
              pinLon={pin ? pin.lon : 999}
              pinTitle={pin?.title ?? ''}
              routeCoordsJson={routeCoordsJson}
              alertsJson={alertsJson}
              showsUserLocation
              onMapTap={(ev) => handleMapTap(ev.nativeEvent.lat, ev.nativeEvent.lon)}
            />
          ) : (
            <View style={[StyleSheet.absoluteFill, ms.fallback, { backgroundColor: c.sunk }]}>
              <Icon name="map" size={40} color={c.ink2} />
              <Txt kind="small" style={ms.fallbackTxt}>
                Bản đồ Apple MapKit chỉ hiển thị khi cài bản .ipa trên iPhone.
              </Txt>
            </View>
          )}

          {/* Top overlay bar */}
          <View style={ms.topWrap}>
            <View style={[ms.topBar, { backgroundColor: c.card, borderColor: c.line }]}>
              <IconButton icon="arrow-back" label="Đóng bản đồ" onPress={onClose} />
              {mode === 'pick' ? (
                <>
                  <TextInput
                    style={[ms.searchInput, { color: c.ink }]}
                    value={query}
                    onChangeText={(t) => {
                      setQuery(t);
                      if (!t.trim()) setResults([]);
                    }}
                    placeholder="Tìm địa điểm, quán, ngõ..."
                    placeholderTextColor={c.hint}
                    returnKeyType="search"
                    onSubmitEditing={() => void doSearch()}
                  />
                  {query ? (
                    <IconButton
                      icon="close"
                      label="Xóa ô tìm kiếm"
                      onPress={() => {
                        setQuery('');
                        setResults([]);
                      }}
                    />
                  ) : null}
                  <IconButton icon="search" label="Tìm địa điểm" filled onPress={() => void doSearch()} />
                </>
              ) : (
                <Txt kind="strong" style={ui.grow}>Bản đồ tuyến đang đi</Txt>
              )}
            </View>

            {mode === 'pick' && (searching || results.length > 0) ? (
              <View style={[ms.resultsBox, { backgroundColor: c.card, borderColor: c.line }]}>
                {searching ? (
                  <View style={ms.searchingRow}>
                    <ActivityIndicator color={c.accent} />
                    <Txt kind="small">Đang tìm địa điểm...</Txt>
                  </View>
                ) : (
                  <ScrollView keyboardShouldPersistTaps="handled" style={ms.resultsScroll}>
                    {results.map((item) => (
                      <Pressable
                        key={item.id}
                        style={[ms.resultRow, { borderColor: c.line }]}
                        onPress={() => void selectSuggestion(item)}
                      >
                        <Icon name="place" size={20} color={c.accent} />
                        <View style={ui.grow}>
                          <Txt kind="strong" numberOfLines={1}>{item.title}</Txt>
                          {item.subtitle ? <Txt kind="small" numberOfLines={1}>{item.subtitle}</Txt> : null}
                        </View>
                      </Pressable>
                    ))}
                  </ScrollView>
                )}
              </View>
            ) : null}
          </View>

          {/* Recenter GPS floating button */}
          <View style={ms.recenterBtn}>
            <IconButton icon="my-location" label="Vị trí của tôi" onPress={recenterUser} />
          </View>

          {/* Bottom sheet */}
          <View style={[ms.sheet, { backgroundColor: c.card, borderColor: c.line }]}>
            {errMsg ? <Txt kind="small" color={c.danger}>{errMsg}</Txt> : null}

            {mode === 'pick' ? (
              pin ? (
                <>
                  <View style={ui.row}>
                    <View style={ui.grow}>
                      <Txt kind="strong" numberOfLines={2}>{pin.title}</Txt>
                      <Txt kind="small">{pin.lat.toFixed(5)}, {pin.lon.toFixed(5)}</Txt>
                    </View>
                    <IconButton
                      icon={isSaved ? 'star' : 'star-border'}
                      label={isSaved ? 'Bỏ lưu điểm này' : 'Lưu điểm yêu thích'}
                      onPress={() => onToggleSave({ name: pin.title, lat: pin.lat, lon: pin.lon })}
                    />
                  </View>

                  {routeSummary ? (
                    <Txt kind="small" color={c.ok}>
                      {fmtDist(routeSummary.distanceM)} · ~{Math.max(1, Math.ceil(routeSummary.durationS / 60))} phút
                      {routeSummary.alleySteps > 0 ? ` · ${routeSummary.alleySteps} hẻm` : ''}
                      {routeSummary.roundaboutSteps > 0 ? ` · ${routeSummary.roundaboutSteps} vòng xoay` : ''}
                    </Txt>
                  ) : null}

                  <View style={ui.row}>
                    {hasRoutingKey ? (
                      <Button
                        icon="route"
                        label="Xem tuyến"
                        busy={previewBusy}
                        style={ui.grow}
                        onPress={() => void handlePreview()}
                      />
                    ) : (
                      <Button
                        icon="check"
                        label="Dùng điểm này"
                        style={ui.grow}
                        onPress={() => onPickOnly(pin)}
                      />
                    )}
                    <Button
                      kind="primary"
                      icon="navigation"
                      label={hasRoutingKey ? 'Bắt đầu dẫn' : 'Chọn điểm'}
                      style={ui.grow}
                      onPress={() => (hasRoutingKey ? onPickAndStart(pin, previewNorm ?? undefined) : onPickOnly(pin))}
                    />
                  </View>
                </>
              ) : (
                <Txt kind="body">Chạm bất kỳ đâu trên bản đồ để thả ghim điểm đến, hoặc tìm địa điểm ở thanh trên.</Txt>
              )
            ) : (
              <>
                {activeRoute?.turnText ? <Txt kind="strong" numberOfLines={2}>{activeRoute.turnText}</Txt> : null}
                {routeSummary ? (
                  <Txt kind="small">
                    {fmtDist(routeSummary.distanceM)} · ~{Math.max(1, Math.ceil(routeSummary.durationS / 60))} phút
                  </Txt>
                ) : null}
                <Button icon="close" label="Đóng bản đồ" onPress={onClose} />
              </>
            )}
          </View>
        </View>
      </SafeAreaView>
    </Modal>
  );
}

const ms = StyleSheet.create({
  fallback: { alignItems: 'center', justifyContent: 'center', padding: 32, gap: 12 },
  fallbackTxt: { textAlign: 'center' },
  topWrap: { position: 'absolute', top: 10, left: 12, right: 12, gap: 8 },
  topBar: {
    flexDirection: 'row',
    alignItems: 'center',
    gap: 8,
    padding: 8,
    borderRadius: 18,
    borderWidth: 1,
  },
  searchInput: { flex: 1, fontSize: 16, minHeight: 40, paddingHorizontal: 4 },
  resultsBox: { borderRadius: 16, borderWidth: 1, overflow: 'hidden', maxHeight: 240 },
  resultsScroll: { maxHeight: 240 },
  searchingRow: { flexDirection: 'row', alignItems: 'center', gap: 10, padding: 14 },
  resultRow: {
    flexDirection: 'row',
    alignItems: 'center',
    gap: 10,
    paddingHorizontal: 14,
    paddingVertical: 12,
    borderBottomWidth: StyleSheet.hairlineWidth,
  },
  recenterBtn: { position: 'absolute', right: 14, bottom: 205 },
  sheet: {
    position: 'absolute',
    left: 12,
    right: 12,
    bottom: 12,
    borderRadius: 20,
    borderWidth: 1,
    padding: 16,
    gap: 12,
  },
});
