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

import { fmtDist, routeProblem } from './labels.ts';
import { loadNativeMapView, type MotoNavNativeInterface, type NativeLocationFix } from './native_bridge.ts';
import {
  encodeRouteCoordsForMap,
  fetchGoongPlaceDetail,
  fetchGoongReverseGeocode,
  findSavedPlace,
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
  coords: Array<[number, number]>; // empty when the route may not be drawn on this map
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
  /** A fresh GPS position; turns the GPS on for it when nothing else uses it. */
  locate: () => Promise<NativeLocationFix>;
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
  locate,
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
  const [here, setHere] = useState<[number, number] | null>(null);
  const [locating, setLocating] = useState(false);
  const me = userLocation ?? here;

  // One number per user action. An answer that comes back under an older number is dropped,
  // so a slow network can never move the pin or attach the previous pin's route.
  const actionRef = useRef(0);
  const newAction = () => {
    setErrMsg('');
    setSearching(false);
    setPreviewBusy(false);
    return ++actionRef.current;
  };

  const lookAt = (at: [number, number]) => {
    setCenter(at);
    setFocusSeq((n) => n + 1);
  };

  const goToMe = async (quiet: boolean) => {
    const action = actionRef.current;
    setLocating(true);
    try {
      const fix = await locate();
      setHere([fix.lat, fix.lon]);
      if (action === actionRef.current) lookAt([fix.lat, fix.lon]);
    } catch (err) {
      if (!quiet && action === actionRef.current) setErrMsg(routeProblem(err).text);
    } finally {
      setLocating(false);
    }
  };

  // Reset modal state every time it opens
  useEffect(() => {
    newAction();
    setResults([]);
    setPreviewNorm(null);
    if (!visible) return;
    setQuery('');
    setPin(initialPin);
    lookAt(initialPin ? [initialPin.lat, initialPin.lon] : me ?? DEFAULT_HANOI);
    if (mode === 'pick' && !initialPin && !userLocation) void goToMe(true);
  }, [visible, mode, initialPin?.lat, initialPin?.lon]); // eslint-disable-line react-hooks/exhaustive-deps

  // Rounded to about 500 m so the pins are not redrawn on every GPS fix while riding
  const alertCenter = (mode === 'pick' && pin ? [pin.lat, pin.lon] : me ?? center).map((v) => Math.round(v * 200) / 200);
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

  const isSaved = pin !== null && findSavedPlace(savedPlaces, pin.lat, pin.lon) !== undefined;

  const doSearch = async () => {
    const q = query.trim();
    if (!q) return;
    Keyboard.dismiss();
    const action = newAction();
    setSearching(true);
    try {
      const refPt = me ?? center;
      const list = await searchPlacesUnified({
        query: q,
        nearLat: refPt[0],
        nearLon: refPt[1],
        provider,
        goongKey,
        nativeSearch: native?.searchPlaces,
      });
      if (action !== actionRef.current) return;
      setResults(list);
      if (list.length === 0) setErrMsg('Không tìm thấy địa điểm phù hợp.');
    } catch {
      if (action === actionRef.current) setErrMsg('Lỗi tìm địa điểm. Kiểm tra mạng rồi thử lại.');
    } finally {
      if (action === actionRef.current) setSearching(false);
    }
  };

  const selectSuggestion = async (item: PlaceSuggestion) => {
    Keyboard.dismiss();
    const action = newAction();
    setResults([]);
    setPreviewNorm(null);
    if (item.lat !== null && item.lon !== null) {
      setPin({ lat: item.lat, lon: item.lon, title: item.title });
      lookAt([item.lat, item.lon]);
      return;
    }
    if (item.placeId && goongKey.trim()) {
      setSearching(true);
      try {
        const detail = await fetchGoongPlaceDetail(item.placeId, goongKey);
        if (action !== actionRef.current) return;
        if (detail) {
          setPin({ lat: detail.lat, lon: detail.lon, title: detail.title || item.title });
          lookAt([detail.lat, detail.lon]);
        } else {
          setErrMsg('Không lấy được tọa độ điểm này.');
        }
      } catch {
        if (action === actionRef.current) setErrMsg('Không lấy được chi tiết địa điểm.');
      } finally {
        if (action === actionRef.current) setSearching(false);
      }
    }
  };

  const handleMapTap = (lat: number, lon: number) => {
    if (mode !== 'pick') return;
    Keyboard.dismiss();
    const action = newAction();
    setResults([]);
    setPreviewNorm(null);
    setPin({ lat, lon, title: 'Điểm đã chạm' });
    const resolveAddr = async () => {
      let addr = '';
      if (goongKey.trim()) {
        addr = await fetchGoongReverseGeocode(lat, lon, goongKey).catch(() => '');
      }
      if (!addr && native?.reverseGeocode) {
        addr = await native.reverseGeocode(lat, lon).catch(() => '');
      }
      if (addr && action === actionRef.current) setPin({ lat, lon, title: addr });
    };
    void resolveAddr();
  };

  const handlePreview = async () => {
    if (!pin || previewBusy) return;
    const action = actionRef.current; // same pin, so its address may still arrive
    setPreviewBusy(true);
    setErrMsg('');
    try {
      const norm = await onPreviewRoute(pin.lat, pin.lon);
      if (action === actionRef.current) setPreviewNorm(norm);
    } catch (err) {
      if (action === actionRef.current) setErrMsg(routeProblem(err).text);
    } finally {
      if (action === actionRef.current) setPreviewBusy(false);
    }
  };

  // Google's terms forbid showing its routes on another company's map
  const canPreview = hasRoutingKey && provider !== 'google';
  const routeHidden = mode === 'ride' && activeRoute !== null && activeRoute.coords.length < 2;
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
            <IconButton icon="my-location" label="Vị trí của tôi" onPress={() => void goToMe(false)} />
          </View>

          {/* Bottom sheet */}
          <View style={[ms.sheet, { backgroundColor: c.card, borderColor: c.line }]}>
            {errMsg ? <Txt kind="small" color={c.danger}>{errMsg}</Txt> : null}
            {locating ? <Txt kind="small">Đang tìm vị trí của bạn...</Txt> : null}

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
                    {canPreview ? (
                      <Button
                        icon="route"
                        label="Xem tuyến"
                        busy={previewBusy}
                        style={ui.grow}
                        onPress={() => void handlePreview()}
                      />
                    ) : null}
                    <Button
                      kind="primary"
                      icon={hasRoutingKey ? 'navigation' : 'check'}
                      label={hasRoutingKey ? 'Bắt đầu dẫn' : 'Chọn điểm này'}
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
                {routeHidden ? (
                  <Txt kind="small">
                    Tuyến của Google không được phép vẽ trên bản đồ Apple. Muốn xem tuyến ở đây, chọn OSM miễn phí hoặc Goong trong Cài đặt.
                  </Txt>
                ) : activeRoute?.turnText ? (
                  <Txt kind="strong" numberOfLines={2}>{activeRoute.turnText}</Txt>
                ) : null}
                {routeSummary && !routeHidden ? (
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
