/**
 * Typed wrapper around the MotoNavNative Expo Swift module.
 * Falls back cleanly when running in non-native environments (e.g. Node unit tests).
 */

export type ActivityMode = 'otherNavigation' | 'automotiveNavigation';

export interface NativeLocationFix {
  tMs: number;
  lat: number;
  lon: number;
  speedMps: number;
  courseDeg: number;
  courseAccDeg: number;
  hAccM: number;
  gpsOk: boolean;
}

export interface NativeSubscription {
  remove(): void;
}

export interface MotoNavNativeInterface {
  startLocation(activityMode: ActivityMode): void;
  setActivityMode(activityMode: ActivityMode): void;
  setLocationStandby(on: boolean): void;
  stopLocation(): void;
  connectBle(peripheralUuid?: string | null): void;
  disconnectBle(): void;
  forgetBle(): void;
  bleMaxWriteLen(): number;
  bleCanWrite(): boolean;
  bleWriteBase64(b64: string): boolean;
  connectTcp(host: string, port: number): void;
  disconnectTcp(): void;
  tcpWriteBase64(b64: string): boolean;
  openMnav(path: string): boolean;
  openBundledMap(): { ok: boolean; tileCount: number; datasetVer: number; signsB64?: string | null };
  getMnavTileBase64(tx: number, ty: number): string | null;
  addListener?(eventName: string, listener: (payload: any) => void): NativeSubscription;
}

export function loadNativeModule(): MotoNavNativeInterface | null {
  try {
    // Dynamic require avoids bundler/Node failure when expo-modules-core is not loaded
    const core = require('expo-modules-core');
    return core.requireOptionalNativeModule('MotoNavNative') as MotoNavNativeInterface | null;
  } catch {
    return null;
  }
}

export function bytesToBase64(bytes: Uint8Array): string {
  if (typeof Buffer !== 'undefined') {
    return Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength).toString('base64');
  }
  let bin = '';
  for (let i = 0; i < bytes.length; i++) bin += String.fromCharCode(bytes[i]);
  return btoa(bin);
}

export function base64ToBytes(b64: string): Uint8Array {
  if (typeof Buffer !== 'undefined') {
    const b = Buffer.from(b64, 'base64');
    return new Uint8Array(b.buffer, b.byteOffset, b.byteLength);
  }
  const bin = atob(b64);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}
