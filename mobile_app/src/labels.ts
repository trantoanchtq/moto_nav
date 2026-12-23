/** Turns protocol, radio and network states into the words and icon names the rider sees. No React here, so Node can test it. */

import {
  MAN_ALLEY_LEFT,
  MAN_ALLEY_RIGHT,
  MAN_ARRIVE,
  MAN_LEFT,
  MAN_RIGHT,
  MAN_ROUNDABOUT,
  MAN_SHARP_LEFT,
  MAN_SHARP_RIGHT,
  MAN_SLIGHT_LEFT,
  MAN_SLIGHT_RIGHT,
  MAN_UTURN_LEFT,
  MAN_UTURN_RIGHT,
} from './protocol_v2.ts';
import type { ParsedGoogleMapsLink } from './route_adapter.ts';

/** lost = was connected, the phone keeps retrying by itself. */
export type LinkState = 'off' | 'connecting' | 'on' | 'lost';

export interface LinkInfo {
  link: LinkState;
  text: string;
  problem?: boolean;
  needsSettings?: boolean;
}

/** CoreBluetooth sends either a word or the raw CBManagerState number. */
export function bleInfo(state: string): LinkInfo {
  switch (state) {
    case 'connected':
      return { link: 'on', text: 'Đã kết nối' };
    case 'discovering':
      return { link: 'connecting', text: 'Đang bắt tay với màn hình' };
    case 'reconnecting':
      return { link: 'lost', text: 'Mất kết nối, đang tự nối lại', problem: true };
    case 'disconnected':
      return { link: 'off', text: 'Chưa kết nối' };
    case '4':
      return { link: 'connecting', text: 'Bluetooth đang tắt. Bật lên là app tự nối.', problem: true };
    case '3':
      return { link: 'off', text: 'App chưa được dùng Bluetooth', problem: true, needsSettings: true };
    case '2':
      return { link: 'off', text: 'Máy này không hỗ trợ Bluetooth LE', problem: true };
    default:
      return { link: 'connecting', text: 'Đang tìm màn hình trên xe' };
  }
}

/** NWConnection.State printed by Swift: "ready", "preparing", "waiting(...)", "failed(...)". */
export function tcpInfo(state: string, host: string): LinkInfo {
  // Exact match: the error text of waiting(...) can itself contain "already"
  if (state === 'ready') return { link: 'on', text: 'Đã kết nối' };
  if (state.startsWith('waiting')) {
    return { link: 'connecting', text: `Chưa tới được ${host}. Kiểm tra Wi-Fi và địa chỉ IP.`, problem: true };
  }
  if (state === 'setup' || state === 'preparing') return { link: 'connecting', text: `Đang gọi ${host}` };
  if (state.startsWith('failed')) return { link: 'off', text: `Không kết nối được ${host}`, problem: true };
  return { link: 'off', text: 'Chưa kết nối' };
}

export function hwName(hw: number): string {
  return hw === 1 ? 'ESP32-C3' : hw === 2 ? 'ESP32-S3' : hw === 3 ? 'Giả lập trên PC' : 'Màn hình lạ';
}

export function fmtDist(m: number): string {
  const v = Math.max(0, m);
  if (v < 100) return `${Math.round(v)} m`;
  if (v < 995) return `${Math.round(v / 10) * 10} m`;
  const km = v / 1000;
  return `${km < 9.95 ? km.toFixed(1).replace('.', ',') : Math.round(km)} km`;
}

/** Minutes left, scaled from the provider's estimate for the whole route. */
export function minutesLeft(durationS: number, totalM: number, remM: number): number {
  if (durationS <= 0 || totalM <= 0) return 0;
  return Math.ceil((durationS * Math.min(1, Math.max(0, remM / totalM))) / 60);
}

export function fmtClock(d: Date): string {
  return `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}`;
}

export type ManeuverIcon =
  | 'turn-left' | 'turn-right' | 'turn-slight-left' | 'turn-slight-right' | 'turn-sharp-left'
  | 'turn-sharp-right' | 'u-turn-left' | 'u-turn-right' | 'roundabout-right' | 'place' | 'straight';

export function maneuverIcon(type: number): ManeuverIcon {
  switch (type) {
    case MAN_LEFT:
    case MAN_ALLEY_LEFT:
      return 'turn-left';
    case MAN_RIGHT:
    case MAN_ALLEY_RIGHT:
      return 'turn-right';
    case MAN_SLIGHT_LEFT:
      return 'turn-slight-left';
    case MAN_SLIGHT_RIGHT:
      return 'turn-slight-right';
    case MAN_SHARP_LEFT:
      return 'turn-sharp-left';
    case MAN_SHARP_RIGHT:
      return 'turn-sharp-right';
    case MAN_UTURN_LEFT:
      return 'u-turn-left';
    case MAN_UTURN_RIGHT:
      return 'u-turn-right';
    case MAN_ROUNDABOUT:
      return 'roundabout-right';
    case MAN_ARRIVE:
      return 'place';
    default:
      return 'straight';
  }
}

/** Map width shown by each manual zoom level; index 0 is auto. Mirrors kZoomTable in core/dead_reckoning.cpp. */
export const ZOOM_WIDTH_M = [0, 60, 85, 115, 155, 210, 300];

export function stepZoom(mode: number, dir: 'in' | 'out'): number {
  if (mode === 0) return dir === 'in' ? 2 : 4; // auto sits around 115-135 m
  return dir === 'in' ? Math.max(1, mode - 1) : Math.min(6, mode + 1);
}

export interface DestInfo {
  usable: boolean;
  title: string;
  detail: string;
  warn?: boolean;
}

export function destInfo(p: ParsedGoogleMapsLink): DestInfo {
  if (p.lat === null || p.lon === null) {
    return {
      usable: false,
      warn: true,
      title: p.addressQuery ?? 'Chưa đọc được link này',
      detail: p.addressQuery
        ? 'Link chỉ có địa chỉ, không có tọa độ. Trong Google Maps hãy nhấn giữ để thả ghim rồi chia sẻ lại.'
        : 'Hãy dán link chia sẻ từ Google Maps hoặc tọa độ dạng 21.0285, 105.8542.',
    };
  }
  const coords = `${p.lat.toFixed(5)}, ${p.lon.toFixed(5)}`;
  if (p.needsUserConfirm) {
    return {
      usable: true,
      warn: true,
      title: 'Giữa khung bản đồ, không phải ghim',
      detail: `${coords}. Điểm này có thể lệch nơi bạn muốn tới. Thả ghim rồi chia sẻ lại sẽ chính xác hơn.`,
    };
  }
  return { usable: true, title: p.addressQuery ?? 'Điểm đã ghim', detail: coords };
}

export interface Problem {
  text: string;
  fix?: 'api-key' | 'ios-settings';
}

export function routeProblem(err: unknown): Problem {
  const msg = String((err as any)?.message ?? err);
  if (msg === 'NO_GPS') return { text: 'Chưa bắt được GPS. Ra chỗ thoáng rồi thử lại.' };
  if (/^Missing/.test(msg)) return { text: 'Chưa có API key để tìm đường.', fix: 'api-key' };
  if (/rate limit/i.test(msg)) return { text: 'Máy chủ OSM miễn phí đang bận. Thử lại sau vài giây hoặc đổi sang Google.' };
  const http = /HTTP (\d+)/.exec(msg)?.[1];
  if (http === '400' || http === '401' || http === '403') {
    return { text: `API key bị từ chối (lỗi ${http}).`, fix: 'api-key' };
  }
  if (http === '429') return { text: 'API key đã hết lượt. Thử lại sau.' };
  if (http) return { text: `Máy chủ tìm đường đang lỗi (${http}). Thử lại sau.` };
  if (/network|timed? ?out/i.test(msg)) return { text: 'Không có mạng. Kiểm tra 4G hoặc Wi-Fi.' };
  if (/^Invalid|< 2 points/.test(msg)) return { text: 'Không tìm thấy đường xe máy tới điểm này.' };
  return { text: `Lỗi tìm đường: ${msg}` };
}

/** CLAuthorizationStatus: 1 restricted, 2 denied. Others need no action from the rider. */
export function gpsAuthProblem(ev: { status?: number; error?: string } | undefined): Problem | null {
  if (ev?.status === 1 || ev?.status === 2) {
    return { text: 'App chưa được dùng vị trí nên không dẫn đường được.', fix: 'ios-settings' };
  }
  return null;
}
