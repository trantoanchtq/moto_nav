/**
 * Pure TypeScript place search, saved/recent destinations, and MapKit JSON serializers.
 * No React imports so Node v22 can test this directly.
 */

import type { NativePlaceResult } from './native_bridge.ts';
import {
  SIGN_CAM_RED_LIGHT,
  SIGN_CAM_SPEED,
  SIGN_ENTER_KDC,
  SIGN_EXIT_KDC,
  SIGN_NO_MOTO_AHEAD,
  SIGN_RAILWAY,
  unitsToLatLon,
} from './protocol_v2.ts';
import { parseGoogleMapsUrl, type RoutingProvider } from './route_adapter.ts';
import type { SignAlertEntry } from './signs_lanes.ts';

export interface PlaceSuggestion {
  id: string;
  title: string;
  subtitle: string;
  lat: number | null;
  lon: number | null;
  placeId: string | null;
  source: 'goong' | 'apple';
}

export interface ResolvedPlace {
  title: string;
  subtitle: string;
  lat: number;
  lon: number;
}

export interface SavedPlace {
  id: string;
  name: string;
  lat: number;
  lon: number;
}

export interface RecentDest {
  name: string;
  lat: number;
  lon: number;
  usedAtIso: string;
}

function approxDistM(lat1: number, lon1: number, lat2: number, lon2: number): number {
  const cosLat = Math.cos((((lat1 + lat2) * 0.5) * Math.PI) / 180.0);
  return Math.hypot((lon2 - lon1) * 111320.0 * cosLat, (lat2 - lat1) * 111320.0);
}

export function classifyDestinationInput(raw: string): 'empty' | 'link_or_coords' | 'search_query' {
  const text = (raw || '').trim();
  if (!text) return 'empty';
  if (/https?:\/\//i.test(text)) return 'link_or_coords';
  const parsed = parseGoogleMapsUrl(text);
  if (parsed.kind === 'query_coords' || parsed.kind === 'exact_pin') return 'link_or_coords';
  return 'search_query';
}

export function parseGoongAutocompleteResponse(data: any): PlaceSuggestion[] {
  const preds = Array.isArray(data?.predictions) ? data.predictions : [];
  const out: PlaceSuggestion[] = [];
  for (const p of preds.slice(0, 8)) {
    const placeId = typeof p?.place_id === 'string' ? p.place_id : '';
    const desc = String(p?.description || '').trim();
    if (!placeId || !desc) continue;
    const main = String(p?.structured_formatting?.main_text || desc.split(',')[0] || desc).trim();
    const sub = String(p?.structured_formatting?.secondary_text || desc.slice(main.length).replace(/^,\s*/, '')).trim();
    out.push({
      id: `goong_${placeId}`,
      title: main,
      subtitle: sub,
      lat: null,
      lon: null,
      placeId,
      source: 'goong',
    });
  }
  return out;
}

export function parseGoongPlaceDetailResponse(data: any): ResolvedPlace | null {
  const res = data?.result;
  const lat = Number(res?.geometry?.location?.lat);
  const lon = Number(res?.geometry?.location?.lng);
  if (!Number.isFinite(lat) || !Number.isFinite(lon) || Math.abs(lat) > 85 || Math.abs(lon) > 180) {
    return null;
  }
  const title = String(res?.name || res?.formatted_address || 'Điểm đến').trim();
  const subtitle = String(res?.formatted_address || '').trim();
  return { title, subtitle, lat, lon };
}

export async function fetchGoongAutocomplete(
  query: string,
  nearLat: number,
  nearLon: number,
  apiKey: string,
): Promise<PlaceSuggestion[]> {
  const q = query.trim();
  if (!q || !apiKey.trim()) return [];
  const url =
    `https://rsapi.goong.io/Place/AutoComplete?input=${encodeURIComponent(q)}` +
    `&location=${nearLat.toFixed(5)},${nearLon.toFixed(5)}&limit=6&api_key=${encodeURIComponent(apiKey.trim())}`;
  const resp = await fetch(url);
  if (!resp.ok) throw new Error(`Goong AutoComplete HTTP ${resp.status}`);
  return parseGoongAutocompleteResponse(await resp.json());
}

export async function fetchGoongPlaceDetail(placeId: string, apiKey: string): Promise<ResolvedPlace | null> {
  if (!placeId || !apiKey.trim()) return null;
  const url =
    `https://rsapi.goong.io/Place/Detail?place_id=${encodeURIComponent(placeId)}` +
    `&api_key=${encodeURIComponent(apiKey.trim())}`;
  const resp = await fetch(url);
  if (!resp.ok) throw new Error(`Goong Place Detail HTTP ${resp.status}`);
  return parseGoongPlaceDetailResponse(await resp.json());
}

export async function fetchGoongReverseGeocode(lat: number, lon: number, apiKey: string): Promise<string> {
  if (!apiKey.trim()) return '';
  const url =
    `https://rsapi.goong.io/Geocode?latlng=${lat.toFixed(6)},${lon.toFixed(6)}` +
    `&api_key=${encodeURIComponent(apiKey.trim())}`;
  const resp = await fetch(url);
  if (!resp.ok) return '';
  const data = await resp.json();
  const first = data?.results?.[0];
  return String(first?.formatted_address || first?.name || '').trim();
}

export async function searchPlacesUnified(params: {
  query: string;
  nearLat: number;
  nearLon: number;
  provider: RoutingProvider;
  goongKey: string;
  nativeSearch?: (query: string, lat: number, lon: number) => Promise<NativePlaceResult[]>;
}): Promise<PlaceSuggestion[]> {
  const q = params.query.trim();
  if (!q) return [];
  if (params.provider === 'goong' && params.goongKey.trim()) {
    try {
      const goongList = await fetchGoongAutocomplete(q, params.nearLat, params.nearLon, params.goongKey);
      if (goongList.length > 0) return goongList;
    } catch {
      // Fall through cleanly to Apple MapKit local search
    }
  }
  if (!params.nativeSearch) return [];
  try {
    const appleList = await params.nativeSearch(q, params.nearLat, params.nearLon);
    return appleList.slice(0, 8).map((item, idx) => ({
      id: `apple_${idx}_${item.lat.toFixed(5)}_${item.lon.toFixed(5)}`,
      title: item.title,
      subtitle: item.subtitle,
      lat: item.lat,
      lon: item.lon,
      placeId: null,
      source: 'apple',
    }));
  } catch {
    return [];
  }
}

/** The saved place at this spot. Position only: two cafes of one chain share a name. */
export function findSavedPlace(list: SavedPlace[], lat: number, lon: number): SavedPlace | undefined {
  return list.find((p) => approxDistM(p.lat, p.lon, lat, lon) <= 30.0);
}

export function upsertSavedPlace(list: SavedPlace[], item: Omit<SavedPlace, 'id'>): SavedPlace[] {
  const place = { name: item.name.trim(), lat: item.lat, lon: item.lon };
  const existing = findSavedPlace(list, item.lat, item.lon);
  if (existing) return list.map((p) => (p === existing ? { ...existing, ...place } : p));
  return [{ id: `saved_${Date.now()}_${Math.round(Math.abs(item.lat * 1000))}`, ...place }, ...list];
}

export function removeSavedPlace(list: SavedPlace[], id: string): SavedPlace[] {
  return list.filter((p) => p.id !== id);
}

export function pushRecentDest(
  list: RecentDest[],
  item: Omit<RecentDest, 'usedAtIso'>,
  max = 6,
): RecentDest[] {
  const filtered = list.filter((r) => approxDistM(r.lat, r.lon, item.lat, item.lon) > 40.0);
  filtered.unshift({
    name: item.name.trim(),
    lat: item.lat,
    lon: item.lon,
    usedAtIso: new Date().toISOString(),
  });
  return filtered.slice(0, max);
}

export function encodeRouteCoordsForMap(coords: Array<[number, number]>, maxPts = 400): string {
  if (coords.length < 2) return '';
  const picked: Array<[number, number]> = [];
  if (coords.length <= maxPts) {
    for (const c of coords) {
      picked.push([Math.round(c[0] * 1e5) / 1e5, Math.round(c[1] * 1e5) / 1e5]);
    }
  } else {
    const step = (coords.length - 1) / (maxPts - 1);
    for (let i = 0; i < maxPts; i++) {
      const idx = i === maxPts - 1 ? coords.length - 1 : Math.round(i * step);
      const c = coords[idx];
      picked.push([Math.round(c[0] * 1e5) / 1e5, Math.round(c[1] * 1e5) / 1e5]);
    }
  }
  return JSON.stringify(picked);
}

export function alertTitle(signType: number, value: number): string {
  if (signType === SIGN_CAM_RED_LIGHT) return 'Camera đèn đỏ';
  if (signType === SIGN_CAM_SPEED) return value > 0 ? `Camera tốc độ ${value}` : 'Camera tốc độ';
  if (signType === SIGN_NO_MOTO_AHEAD) return 'Cấm xe máy';
  if (signType === SIGN_RAILWAY) return 'Đường sắt';
  if (signType === SIGN_ENTER_KDC) return 'Vào khu dân cư';
  if (signType === SIGN_EXIT_KDC) return 'Hết khu dân cư';
  return 'Cảnh báo';
}

export function selectNearbyAlertsForMap(
  alerts: SignAlertEntry[],
  centerLat: number,
  centerLon: number,
  radiusM = 3000,
  limit = 50,
): string {
  const candidates: Array<{ distM: number; lat: number; lon: number; type: number; title: string }> = [];
  for (const a of alerts) {
    if (a.signType !== SIGN_CAM_RED_LIGHT && a.signType !== SIGN_CAM_SPEED && a.signType !== SIGN_NO_MOTO_AHEAD) {
      continue;
    }
    const [la, lo] = unitsToLatLon(a.x, a.y);
    const d = approxDistM(centerLat, centerLon, la, lo);
    if (d <= radiusM) {
      candidates.push({
        distM: d,
        lat: Math.round(la * 1e5) / 1e5,
        lon: Math.round(lo * 1e5) / 1e5,
        type: a.signType,
        title: alertTitle(a.signType, a.value),
      });
    }
  }
  candidates.sort((a, b) => a.distM - b.distM);
  return JSON.stringify(
    candidates.slice(0, limit).map(({ lat, lon, type, title }) => ({ lat, lon, type, title })),
  );
}
