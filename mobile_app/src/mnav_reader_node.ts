/**
 * Node.js-only .mnav reader for Windows automated testing of mobile_app/src/.
 * Mirrors MotoNavNativeModule's MnavMappedReader (sorted i32 tx,i32 ty index + zstd payload).
 * Kept separate from React Native entrypoints so Metro never bundles node:fs/node:zlib.
 */

import fs from 'node:fs';
import zlib from 'node:zlib';

interface MnavIndexEntry {
  tx: number;
  ty: number;
  offset: number;
  compLen: number;
  rawLen: number;
}

export class MnavNodeReader {
  readonly version: number;
  readonly datasetVer: number;
  readonly tileCount: number;
  private rawFile: Buffer;
  private entries: MnavIndexEntry[] = [];

  constructor(filePath: string) {
    this.rawFile = fs.readFileSync(filePath);
    if (this.rawFile.length < 24) throw new Error('File too small for .mnav');
    const magic = this.rawFile.subarray(0, 4).toString('ascii');
    const ver = this.rawFile.readUInt32LE(4);
    this.version = ver;
    this.datasetVer = this.rawFile.readUInt32LE(8);
    this.tileCount = this.rawFile.readUInt32LE(12);
    const indexOff = this.rawFile.readUInt32LE(16);
    if (magic !== 'MNAV' || (ver !== 1 && ver !== 2)) {
      throw new Error(`Invalid .mnav header: ${magic} v${ver}`);
    }
    for (let i = 0; i < this.tileCount; i++) {
      const base = indexOff + i * 16;
      this.entries.push({
        tx: this.rawFile.readInt32LE(base),
        ty: this.rawFile.readInt32LE(base + 4),
        offset: this.rawFile.readUInt32LE(base + 8),
        compLen: this.rawFile.readUInt16LE(base + 12),
        rawLen: this.rawFile.readUInt16LE(base + 14),
      });
    }
  }

  getTile(tx: number, ty: number): Uint8Array | null {
    let lo = 0;
    let hi = this.entries.length - 1;
    while (lo <= hi) {
      const mid = (lo + hi) >> 1;
      const e = this.entries[mid];
      if (e.tx === tx && e.ty === ty) {
        const slice = this.rawFile.subarray(e.offset, e.offset + e.compLen);
        const decomp = this.version === 1 ? zlib.zstdDecompressSync(slice) : zlib.inflateRawSync(slice);
        if (decomp.length !== e.rawLen) {
          throw new Error(`Corrupt tile (${tx},${ty}) len ${decomp.length} != ${e.rawLen}`);
        }
        return new Uint8Array(decomp.buffer, decomp.byteOffset, decomp.byteLength);
      }
      if (e.tx < tx || (e.tx === tx && e.ty < ty)) {
        lo = mid + 1;
      } else {
        hi = mid - 1;
      }
    }
    return null;
  }

  allKeys(): Array<[number, number]> {
    return this.entries.map((e) => [e.tx, e.ty]);
  }
}
