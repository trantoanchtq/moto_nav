/**
 * MotoNav v2.1 Routing Adapter + Google Maps Share Link Resolver.
 * - Supports Goong Directions v2 (vehicle=motorcycle) & Google Routes v2 (TWO_WHEELER, HIGH_QUALITY)
 * - Enriches Vietnamese instructions (roundabout exit regex, hẻm/ngõ/ngách/kiệt detection)
 * - Parses shared Google Maps URLs prioritizing true destination pins (!3d<lat>!4d<lng>),
 *   NEVER treating viewport @lat,lng as verified destination without user confirmation.
 */

import {
  MAN_ALLEY_LEFT,
  MAN_ALLEY_RIGHT,
  MAN_ARRIVE,
  MAN_DEPART,
  MAN_LEFT,
  MAN_RIGHT,
  MAN_ROUNDABOUT,
  MAN_SHARP_LEFT,
  MAN_SHARP_RIGHT,
  MAN_SLIGHT_LEFT,
  MAN_SLIGHT_RIGHT,
  MAN_STRAIGHT,
  MAN_UTURN_LEFT,
  MAN_UTURN_RIGHT,
  cosLat0Q15,
  latLonToUnits,
} from './protocol_v2.ts';
import { RouteGeometry, type RouteManeuver } from './nav_engine.ts';

export type RoutingProvider = 'valhalla' | 'google' | 'goong';

export const VALHALLA_DEFAULT_URL = 'https://valhalla1.openstreetmap.de/route';

export function providerNeedsApiKey(provider: RoutingProvider): boolean {
  return provider !== 'valhalla';
}

export function normalizeRoutingPrefs(
  savedProvider: unknown,
  savedApiKeys: unknown,
): { provider: RoutingProvider; apiKeys: Record<RoutingProvider, string> } {
  const apiKeys: Record<RoutingProvider, string> = { valhalla: '', google: '', goong: '' };
  if (savedApiKeys && typeof savedApiKeys === 'object') {
    const rec = savedApiKeys as Record<string, unknown>;
    if (typeof rec.valhalla === 'string') apiKeys.valhalla = rec.valhalla;
    if (typeof rec.google === 'string') apiKeys.google = rec.google;
    if (typeof rec.goong === 'string') apiKeys.goong = rec.goong;
  }
  let provider: RoutingProvider = 'valhalla';
  if (savedProvider === 'valhalla' || savedProvider === 'google') {
    provider = savedProvider;
  } else if (savedProvider === 'goong' && apiKeys.goong.trim() !== '') {
    provider = 'goong';
  }
  return { provider, apiKeys };
}

export interface RouteStep {
  instruction: string;
  distanceM: number;
  maneuver: string;
  roundaboutExit: number;
  isAlley: boolean;
}

export interface NormalizedRoute {
  provider: RoutingProvider;
  distanceM: number;
  durationS: number;
  coords: Array<[number, number]>; // [lat, lon]
  steps: RouteStep[];
  alleySteps: number;
  roundaboutSteps: number;
}

export interface ParsedGoogleMapsLink {
  kind: 'exact_pin' | 'query_coords' | 'address_only' | 'viewport_only' | 'unknown';
  lat: number | null;
  lon: number | null;
  addressQuery: string | null;
  needsUserConfirm: boolean;
  resolvedUrl: string;
}

const ALLEY_RE = /(?:^|[\s,/.-])(hẻm|ngõ|ngách|kiệt)(?=$|[\s,/.-])/iu;
const ROUNDABOUT_EXIT_RE = /lối ra thứ\s+(\d+)/iu;

function decodePolyline(encoded: string, scale: number): Array<[number, number]> {
  const pts: Array<[number, number]> = [];
  let idx = 0;
  let lat = 0;
  let lng = 0;
  const n = encoded.length;
  while (idx < n) {
    for (let coordIdx = 0; coordIdx < 2; coordIdx++) {
      let shift = 0;
      let result = 0;
      while (idx < n) {
        const b = encoded.charCodeAt(idx++) - 63;
        result |= (b & 0x1f) << shift;
        shift += 5;
        if (b < 0x20) break;
      }
      const delta = result & 1 ? ~(result >> 1) : result >> 1;
      if (coordIdx === 0) lat += delta;
      else lng += delta;
    }
    pts.push([lat / scale, lng / scale]);
  }
  return pts;
}

export function decodePolyline5(encoded: string): Array<[number, number]> {
  return decodePolyline(encoded, 1e5);
}

export function decodePolyline6(encoded: string): Array<[number, number]> {
  return decodePolyline(encoded, 1e6);
}

export function enrichVietnamInstruction(text: string): { roundaboutExit: number; isAlley: boolean } {
  const clean = text || '';
  const mExit = ROUNDABOUT_EXIT_RE.exec(clean);
  const isAlley = ALLEY_RE.test(clean);
  return {
    roundaboutExit: mExit ? parseInt(mExit[1], 10) : 0,
    isAlley,
  };
}

export function mapStepManeuverType(rawManeuver: string, isAlley: boolean, roundaboutExit: number): number {
  const m = (rawManeuver || '').toLowerCase();
  if (roundaboutExit > 0 || m.includes('roundabout')) return MAN_ROUNDABOUT;
  if (m.includes('uturn-right') || m.includes('uturn_right')) return MAN_UTURN_RIGHT;
  if (m.includes('uturn') || m.includes('u-turn')) return MAN_UTURN_LEFT;
  if (m.includes('sharp-left') || m.includes('sharp_left')) return MAN_SHARP_LEFT;
  if (m.includes('sharp-right') || m.includes('sharp_right')) return MAN_SHARP_RIGHT;
  if (m.includes('slight-left') || m.includes('slight_left')) return MAN_SLIGHT_LEFT;
  if (m.includes('slight-right') || m.includes('slight_right')) return MAN_SLIGHT_RIGHT;
  if (m.includes('left')) return isAlley ? MAN_ALLEY_LEFT : MAN_LEFT;
  if (m.includes('right')) return isAlley ? MAN_ALLEY_RIGHT : MAN_RIGHT;
  if (m.includes('depart')) return MAN_DEPART;
  if (m.includes('arrive')) return MAN_ARRIVE;
  return MAN_STRAIGHT;
}

export function parseGoongDirectionsResponse(data: any): NormalizedRoute {
  const route = data?.routes?.[0];
  const leg = route?.legs?.[0];
  if (!route || !leg) throw new Error('Invalid Goong directions payload');
  const steps: RouteStep[] = [];
  const stepCoords: Array<[number, number]> = [];
  let alleySteps = 0;
  let roundaboutSteps = 0;
  for (const st of leg.steps || []) {
    const instr = String(st.html_instructions || '').replace(/<[^>]+>/g, '').trim();
    const enr = enrichVietnamInstruction(instr);
    if (enr.isAlley) alleySteps += 1;
    if (enr.roundaboutExit > 0) roundaboutSteps += 1;
    const stPoly = st.polyline?.points;
    if (typeof stPoly === 'string' && stPoly.length > 0) {
      for (const pt of decodePolyline5(stPoly)) {
        const last = stepCoords[stepCoords.length - 1];
        if (!last || Math.abs(last[0] - pt[0]) > 1e-6 || Math.abs(last[1] - pt[1]) > 1e-6) {
          stepCoords.push(pt);
        }
      }
    }
    steps.push({
      instruction: instr,
      distanceM: Number(st.distance?.value || 0),
      maneuver: String(st.maneuver || ''),
      roundaboutExit: enr.roundaboutExit,
      isAlley: enr.isAlley,
    });
  }
  const coords = stepCoords.length >= 2 ? stepCoords : decodePolyline5(route.overview_polyline?.points || '');
  return {
    provider: 'goong',
    distanceM: Number(leg.distance?.value || 0),
    durationS: Number(leg.duration?.value || 0),
    coords,
    steps,
    alleySteps,
    roundaboutSteps,
  };
}

export function parseGoogleRoutesResponse(data: any): NormalizedRoute {
  const route = data?.routes?.[0];
  if (!route) throw new Error('Invalid Google Routes payload');
  const coords = decodePolyline5(route.polyline?.encodedPolyline || '');
  const durRaw = String(route.duration || '0s').replace(/s$/, '');
  const steps: RouteStep[] = [];
  let alleySteps = 0;
  let roundaboutSteps = 0;
  for (const st of route.legs?.[0]?.steps || []) {
    const nav = st.navigationInstruction || {};
    const instr = String(nav.instructions || '').trim();
    const enr = enrichVietnamInstruction(instr);
    if (enr.isAlley) alleySteps += 1;
    if (enr.roundaboutExit > 0) roundaboutSteps += 1;
    steps.push({
      instruction: instr,
      distanceM: Number(st.distanceMeters || 0),
      maneuver: String(nav.maneuver || ''),
      roundaboutExit: enr.roundaboutExit,
      isAlley: enr.isAlley,
    });
  }
  return {
    provider: 'google',
    distanceM: Number(route.distanceMeters || 0),
    durationS: Math.round(Number(durRaw) || 0),
    coords,
    steps,
    alleySteps,
    roundaboutSteps,
  };
}

function valhallaManeuverName(type: number): string {
  switch (type) {
    case 1:
    case 2:
    case 3:
      return 'depart';
    case 4:
    case 5:
    case 6:
      return 'arrive';
    case 9:
    case 18:
    case 20:
    case 23:
    case 27:
    case 37:
      return 'slight-right';
    case 10:
      return 'turn-right';
    case 11:
      return 'sharp-right';
    case 12:
      return 'uturn-right';
    case 13:
      return 'uturn-left';
    case 14:
      return 'sharp-left';
    case 15:
      return 'turn-left';
    case 16:
    case 19:
    case 21:
    case 24:
    case 38:
      return 'slight-left';
    case 26:
      return 'roundabout';
    default:
      return 'straight';
  }
}

export function parseValhallaRouteResponse(data: any): NormalizedRoute {
  const leg = data?.trip?.legs?.[0];
  if (!leg || typeof leg.shape !== 'string') throw new Error('Invalid Valhalla route payload');
  const coords = decodePolyline6(leg.shape);
  if (coords.length < 2) throw new Error('Invalid Valhalla route: < 2 points');
  const steps: RouteStep[] = [];
  let alleySteps = 0;
  let roundaboutSteps = 0;
  for (const m of leg.maneuvers || []) {
    const instr = String(m.instruction || '').trim().replace(/\.$/, '');
    const enr = enrichVietnamInstruction(instr);
    const typeNum = Number(m.type || 0);
    const roundaboutExit =
      typeNum === 26 ? Number(m.roundabout_exit_count || 0) || enr.roundaboutExit : 0;
    if (enr.isAlley) alleySteps += 1;
    if (typeNum === 26 || roundaboutExit > 0) roundaboutSteps += 1;
    steps.push({
      instruction: instr,
      distanceM: Math.round(Number(m.length || 0) * 1000),
      maneuver: valhallaManeuverName(typeNum),
      roundaboutExit,
      isAlley: enr.isAlley,
    });
  }
  return {
    provider: 'valhalla',
    distanceM: Math.round(Number(leg.summary?.length ?? data?.trip?.summary?.length ?? 0) * 1000),
    durationS: Math.round(Number(leg.summary?.time ?? data?.trip?.summary?.time ?? 0)),
    coords,
    steps,
    alleySteps,
    roundaboutSteps,
  };
}

export async function fetchValhallaRoute(
  origin: [number, number],
  dest: [number, number],
  endpoint = VALHALLA_DEFAULT_URL,
): Promise<NormalizedRoute> {
  const ctrl = new AbortController();
  const timer = setTimeout(() => ctrl.abort(), 15000);
  try {
    const resp = await fetch(endpoint, {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        'User-Agent': 'MotoNav/2.1',
      },
      body: JSON.stringify({
        locations: [
          { lat: origin[0], lon: origin[1] },
          { lat: dest[0], lon: dest[1] },
        ],
        costing: 'motorcycle',
        costing_options: { motorcycle: { use_highways: 0.2, use_trails: 0.0 } },
        directions_options: { units: 'kilometers', language: 'vi-VN' },
      }),
      signal: ctrl.signal,
    });
    if (!resp.ok) {
      if (resp.status === 400) throw new Error('Invalid Valhalla route: no motorcycle path');
      if (resp.status === 429) throw new Error('Valhalla rate limit (429)');
      throw new Error(`Valhalla HTTP ${resp.status}`);
    }
    return parseValhallaRouteResponse(await resp.json());
  } catch (err: any) {
    if (err?.name === 'AbortError') throw new Error('Valhalla request timed out');
    throw err;
  } finally {
    clearTimeout(timer);
  }
}

export async function fetchGoongRoute(
  origin: [number, number],
  dest: [number, number],
  apiKey: string,
): Promise<NormalizedRoute> {
  if (!apiKey) throw new Error('Missing GOONG_API_KEY');
  const url =
    `https://rsapi.goong.io/v2/direction?origin=${origin[0]},${origin[1]}` +
    `&destination=${dest[0]},${dest[1]}&vehicle=motorcycle&api_key=${encodeURIComponent(apiKey)}`;
  const resp = await fetch(url);
  if (!resp.ok) throw new Error(`Goong HTTP ${resp.status}`);
  return parseGoongDirectionsResponse(await resp.json());
}

export async function fetchGoogleRoute(
  origin: [number, number],
  dest: [number, number],
  apiKey: string,
  iosBundleId = '',
): Promise<NormalizedRoute> {
  if (!apiKey) throw new Error('Missing GOOGLE_MAPS_API_KEY');
  const headers: Record<string, string> = {
    'Content-Type': 'application/json',
    'X-Goog-Api-Key': apiKey,
    'X-Goog-FieldMask': 'routes.distanceMeters,routes.duration,routes.polyline.encodedPolyline,routes.legs.steps',
  };
  if (iosBundleId) headers['X-Ios-Bundle-Identifier'] = iosBundleId;
  const resp = await fetch('https://routes.googleapis.com/directions/v2:computeRoutes', {
    method: 'POST',
    headers,
    body: JSON.stringify({
      origin: { location: { latLng: { latitude: origin[0], longitude: origin[1] } } },
      destination: { location: { latLng: { latitude: dest[0], longitude: dest[1] } } },
      travelMode: 'TWO_WHEELER',
      routingPreference: 'TRAFFIC_AWARE',
      polylineQuality: 'HIGH_QUALITY',
      languageCode: 'vi',
      units: 'METRIC',
    }),
  });
  if (!resp.ok) throw new Error(`Google Routes HTTP ${resp.status}`);
  return parseGoogleRoutesResponse(await resp.json());
}

export function streetForDisplay(instruction: string): string {
  const first = (instruction || '').normalize('NFC').split(/\r?\n/, 1)[0].trim();
  const m = /^.*\s+vào\s+(.+)$/iu.exec(first);
  return m ? m[1].trim() : first;
}

export function toRouteGeometry(routeId: number, norm: NormalizedRoute): RouteGeometry {
  if (norm.coords.length < 2) throw new Error('Normalized route has < 2 points');
  const cosLat = cosLat0Q15(norm.coords[0][0]) / 32768.0;
  const ptsU = norm.coords.map(([lat, lon]) => latLonToUnits(lat, lon));
  const mPerUnit = 0.5 * cosLat;
  let totalPtsM = 0.0;
  for (let i = 0; i < ptsU.length - 1; i++) {
    totalPtsM += Math.hypot(ptsU[i + 1][0] - ptsU[i][0], ptsU[i + 1][1] - ptsU[i][1]) * mPerUnit;
  }

  const maneuvers: RouteManeuver[] = [];
  let sCursor = 0.0;
  for (const st of norm.steps) {
    const mType = mapStepManeuverType(st.maneuver, st.isAlley, st.roundaboutExit);
    maneuvers.push({
      sTurnM: Math.min(totalPtsM, sCursor),
      type: mType,
      exitOrMod: st.roundaboutExit,
      street: st.instruction,
    });
    sCursor += st.distanceM;
  }
  const lastType = maneuvers.length > 0 ? maneuvers[maneuvers.length - 1].type : -1;
  if (lastType !== MAN_ARRIVE) {
    maneuvers.push({
      sTurnM: totalPtsM,
      type: MAN_ARRIVE,
      exitOrMod: 0,
      street: 'Đích đến',
    });
  }
  return new RouteGeometry(routeId, ptsU, cosLat, maneuvers);
}

function safeDecode(s: string): string {
  const plain = s.replace(/\+/g, ' ');
  try {
    return decodeURIComponent(plain);
  } catch {
    return plain;
  }
}

/**
 * Extract true destination pin from Google Maps URLs (Section 4.1):
 * Priority 1: `!3d<lat>!4d<lng>` (actual pinned place coordinate, never viewport)
 * Priority 2: `?q=<lat>,<lng>` or `destination=<lat>,<lng>`
 * Fallback: address from `/place/<name>/` or `?q=<address>` -> needsUserConfirm = true
 * Last resort: `@<lat>,<lng>` viewport center -> marked viewport_only + needsUserConfirm = true
 */
export function parseGoogleMapsUrl(rawUrl: string): ParsedGoogleMapsLink {
  const text = (rawUrl || '').trim();
  // The Google Maps share sheet copies "Place name\nhttps://..." so keep only the link
  const url = /https?:\/\/\S+/i.exec(text)?.[0] ?? text;

  // Bare "21.0285, 105.8542" typed or copied from Google Maps
  const bare = /^\(?(-?\d{1,2}\.\d+)\s*[,;\s]\s*(-?\d{1,3}\.\d+)\)?$/.exec(text);
  if (bare && Math.abs(parseFloat(bare[1])) <= 85 && Math.abs(parseFloat(bare[2])) <= 180) {
    return {
      kind: 'query_coords',
      lat: parseFloat(bare[1]),
      lon: parseFloat(bare[2]),
      addressQuery: null,
      needsUserConfirm: false,
      resolvedUrl: text,
    };
  }

  const placeM = /\/maps\/place\/([^/@?]+)/.exec(url);
  const placeName = placeM ? safeDecode(placeM[1]) : null;

  // Priority 1: !3d<lat>!4d<lng>
  const pinMatches = Array.from(url.matchAll(/!3d(-?\d+(?:\.\d+)?)!4d(-?\d+(?:\.\d+)?)/g));
  if (pinMatches.length > 0) {
    const last = pinMatches[pinMatches.length - 1];
    return {
      kind: 'exact_pin',
      lat: parseFloat(last[1]),
      lon: parseFloat(last[2]),
      addressQuery: placeName,
      needsUserConfirm: false,
      resolvedUrl: url,
    };
  }

  // Priority 2: explicit query/destination lat,lng
  const qCoord = /[?&](?:q|destination|daddr)=(-?\d+(?:\.\d+)?),(-?\d+(?:\.\d+)?)/.exec(url);
  if (qCoord) {
    return {
      kind: 'query_coords',
      lat: parseFloat(qCoord[1]),
      lon: parseFloat(qCoord[2]),
      addressQuery: null,
      needsUserConfirm: false,
      resolvedUrl: url,
    };
  }

  // Extract place name or address query if present
  let addressQuery = placeName;
  if (!addressQuery) {
    const qText = /[?&](?:q|destination)=([^&]+)/.exec(url);
    if (qText) addressQuery = safeDecode(qText[1]);
  }
  if (addressQuery) {
    return {
      kind: 'address_only',
      lat: null,
      lon: null,
      addressQuery,
      needsUserConfirm: true,
      resolvedUrl: url,
    };
  }

  // Last resort: viewport center @lat,lng (must ask rider confirmation, never trust blindly)
  const atM = /@(-?\d+(?:\.\d+)?),(-?\d+(?:\.\d+)?)/.exec(url);
  if (atM) {
    return {
      kind: 'viewport_only',
      lat: parseFloat(atM[1]),
      lon: parseFloat(atM[2]),
      addressQuery: null,
      needsUserConfirm: true,
      resolvedUrl: url,
    };
  }

  return {
    kind: 'unknown',
    lat: null,
    lon: null,
    addressQuery: null,
    needsUserConfirm: true,
    resolvedUrl: url,
  };
}

export async function resolveGoogleMapsLink(rawUrl: string): Promise<ParsedGoogleMapsLink> {
  const parsed = parseGoogleMapsUrl(rawUrl);
  const trimmed = parsed.resolvedUrl;
  if (parsed.kind === 'exact_pin' || parsed.kind === 'query_coords') return parsed;
  if (/^https?:\/\/(maps\.app\.goo\.gl|goo\.gl\/maps)/i.test(trimmed)) {
    const resp = await fetch(trimmed, { redirect: 'follow' });
    return parseGoogleMapsUrl(resp.url || trimmed);
  }
  return parsed;
}
