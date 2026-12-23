#!/usr/bin/env python3
"""
MotoNav v2.1 Offline Tile Pipeline (.osm.pbf / demo -> .mnav)

- Pure-Python OSM .pbf parser (zlib + protobuf wire decoder; zero C-wheel deps)
- Projects EPSG:3857 quantized to 0.5m integer units (i32 X, Y)
- Exact 256m (512 unit) tile clipping (0..512 inclusive, zero padding)
- Douglas-Peucker simplification (epsilon = 0.75m = 1.5 units) preserving tile edges & junctions
- Pre-encodes exact Protocol v2.1 0x04 TILE payloads (<= 3838B budget: drop labels, then short class-0 alleys)
- Zstd compresses each tile and packs sorted (i32 tx, i32 ty) index for mmap + binary search
"""

from __future__ import annotations

import argparse
import bisect
import csv
import json
import math
import mmap
import os
import re
import statistics
import struct
import time
import zlib
from collections import defaultdict
from pathlib import Path

try:
    from compression import zstd as _stdlib_zstd
except ImportError:
    _stdlib_zstd = None

try:
    import zstandard as _zstd_pkg
except ImportError:
    _zstd_pkg = None

from protocol_v2 import (
    MAX_TILE_BODY_BYTES,
    SIGN_CAM_RED_LIGHT,
    SIGN_CAM_SPEED,
    SIGN_ENTER_KDC,
    SIGN_EXIT_KDC,
    SIGN_HAZARD_BUMP,
    SIGN_LIMIT_RESIDENTIAL,
    SIGN_LIMIT_VERIFIED,
    SIGN_NO_MOTO_AHEAD,
    SIGN_RAILWAY,
    TileLabel,
    TilePolyline,
    encode_tile_body,
    latlon_to_units,
    tile_index_of,
)

MNAV_MAGIC = b"MNAV"
MNAV_VERSION_ZSTD = 1
MNAV_VERSION_DEFLATE = 2
MNAV_VERSION = MNAV_VERSION_DEFLATE
MNSG_MAGIC = b"MNSG"
MNSG_VERSION = 1


def zstd_compress(data: bytes) -> bytes:
    if _stdlib_zstd is not None:
        return _stdlib_zstd.compress(data, level=6)
    if _zstd_pkg is not None:
        return _zstd_pkg.ZstdCompressor(level=6).compress(data)
    return zlib.compress(data, level=6)


def zstd_decompress(data: bytes) -> bytes:
    if _stdlib_zstd is not None:
        return _stdlib_zstd.decompress(data)
    if _zstd_pkg is not None:
        return _zstd_pkg.ZstdDecompressor().decompress(data)
    return zlib.decompress(data)


def deflate_raw_compress(data: bytes) -> bytes:
    # RFC 1951 raw DEFLATE (wbits=-15), matching Apple Compression framework COMPRESSION_ZLIB
    c = zlib.compressobj(level=6, method=zlib.DEFLATED, wbits=-15)
    return c.compress(data) + c.flush()


def deflate_raw_decompress(data: bytes) -> bytes:
    return zlib.decompress(data, wbits=-15)


# --- Minimal Pure-Python Protobuf / OSM PBF Parser ---
def _read_varint(buf: bytes, pos: int) -> tuple[int, int]:
    res = 0
    shift = 0
    while True:
        b = buf[pos]
        pos += 1
        res |= (b & 0x7F) << shift
        if not (b & 0x80):
            return res, pos
        shift += 7


def _read_svarint(buf: bytes, pos: int) -> tuple[int, int]:
    v, pos = _read_varint(buf, pos)
    return ((v >> 1) ^ -(v & 1)), pos


def _iter_pb_fields(buf: bytes):
    pos = 0
    n = len(buf)
    while pos < n:
        tag, pos = _read_varint(buf, pos)
        fn = tag >> 3
        wt = tag & 7
        if wt == 0:
            v, pos = _read_varint(buf, pos)
            yield fn, wt, v
        elif wt == 2:
            ln, pos = _read_varint(buf, pos)
            yield fn, wt, buf[pos:pos + ln]
            pos += ln
        elif wt == 5:
            yield fn, wt, buf[pos:pos + 4]
            pos += 4
        elif wt == 1:
            yield fn, wt, buf[pos:pos + 8]
            pos += 8
        else:
            raise ValueError(f"Unsupported protobuf wire type {wt}")


def _decode_packed_varints(buf: bytes, signed: bool = False) -> list[int]:
    out = []
    pos = 0
    n = len(buf)
    while pos < n:
        v, pos = _read_svarint(buf, pos) if signed else _read_varint(buf, pos)
        out.append(v)
    return out


def parse_osm_pbf_full(
    pbf_path: Path,
    bbox: tuple[float, float, float, float] | None = None,
) -> tuple[dict[int, tuple[float, float]], list[tuple[list[int], dict[str, str]]], list[tuple[float, float, dict[str, str]]]]:
    nodes: dict[int, tuple[float, float]] = {}
    ways: list[tuple[list[int], dict[str, str]]] = []
    tagged_nodes: list[tuple[float, float, dict[str, str]]] = []
    pad = 0.015
    min_lat = (bbox[0] - pad) if bbox else -90.0
    min_lon = (bbox[1] - pad) if bbox else -180.0
    max_lat = (bbox[2] + pad) if bbox else 90.0
    max_lon = (bbox[3] + pad) if bbox else 180.0

    def in_box(lat: float, lon: float) -> bool:
        return (min_lat <= lat <= max_lat) and (min_lon <= lon <= max_lon)

    with open(pbf_path, "rb") as fp:
        while True:
            hdr_len_b = fp.read(4)
            if not hdr_len_b:
                break
            hdr_len = struct.unpack(">I", hdr_len_b)[0]
            hdr_raw = fp.read(hdr_len)
            blob_type = ""
            datasize = 0
            for fn, wt, val in _iter_pb_fields(hdr_raw):
                if fn == 1 and wt == 2:
                    blob_type = val.decode("utf-8")
                elif fn == 3 and wt == 0:
                    datasize = val
            blob_raw = fp.read(datasize)
            if blob_type != "OSMData":
                continue

            raw_data = b""
            zlib_data = b""
            for fn, wt, val in _iter_pb_fields(blob_raw):
                if fn == 1 and wt == 2:
                    raw_data = val
                elif fn == 3 and wt == 2:
                    zlib_data = val
            pblk = zlib.decompress(zlib_data) if zlib_data else raw_data

            strings: list[str] = []
            granularity = 100
            lat_off = 0
            lon_off = 0
            pgroups: list[bytes] = []
            for fn, wt, val in _iter_pb_fields(pblk):
                if fn == 1 and wt == 2:
                    for sfn, swt, sval in _iter_pb_fields(val):
                        if sfn == 1 and swt == 2:
                            strings.append(sval.decode("utf-8", errors="replace"))
                elif fn == 2 and wt == 2:
                    pgroups.append(val)
                elif fn == 17 and wt == 0:
                    granularity = val
                elif fn == 19 and wt == 0:
                    lat_off = (val - (1 << 64)) if val >= (1 << 63) else val
                elif fn == 20 and wt == 0:
                    lon_off = (val - (1 << 64)) if val >= (1 << 63) else val

            for grp in pgroups:
                for fn, wt, val in _iter_pb_fields(grp):
                    if fn == 2 and wt == 2:  # DenseNodes
                        ids, lats, lons, keys_vals = [], [], [], []
                        for dfn, dwt, dval in _iter_pb_fields(val):
                            if dfn == 1 and dwt == 2:
                                ids = _decode_packed_varints(dval, signed=True)
                            elif dfn == 8 and dwt == 2:
                                lats = _decode_packed_varints(dval, signed=True)
                            elif dfn == 9 and dwt == 2:
                                lons = _decode_packed_varints(dval, signed=True)
                            elif dfn == 10 and dwt == 2:
                                keys_vals = _decode_packed_varints(dval, signed=False)
                        nid = 0
                        clat = 0
                        clon = 0
                        kv_idx = 0
                        kv_len = len(keys_vals)
                        for i in range(len(ids)):
                            nid += ids[i]
                            clat += lats[i]
                            clon += lons[i]
                            lat = 1e-9 * (lat_off + granularity * clat)
                            lon = 1e-9 * (lon_off + granularity * clon)
                            inside = (bbox is None) or in_box(lat, lon)
                            if inside:
                                nodes[nid] = (lat, lon)
                            if kv_idx < kv_len:
                                ntags: dict[str, str] = {}
                                while kv_idx < kv_len:
                                    k = keys_vals[kv_idx]
                                    kv_idx += 1
                                    if k == 0:
                                        break
                                    if kv_idx < kv_len:
                                        v = keys_vals[kv_idx]
                                        kv_idx += 1
                                        if inside and k < len(strings) and v < len(strings):
                                            ntags[strings[k]] = strings[v]
                                if inside and ntags:
                                    tagged_nodes.append((lat, lon, ntags))
                    elif fn == 1 and wt == 2:  # Node
                        nid, nlat, nlon = 0, 0, 0
                        nkeys, nvals = [], []
                        for nfn, nwt, nval in _iter_pb_fields(val):
                            if nfn == 1 and nwt == 0:
                                nid = (nval >> 1) ^ -(nval & 1)
                            elif nfn == 2 and nwt == 2:
                                nkeys = _decode_packed_varints(nval, signed=False)
                            elif nfn == 3 and nwt == 2:
                                nvals = _decode_packed_varints(nval, signed=False)
                            elif nfn == 8 and nwt == 0:
                                nlat = (nval >> 1) ^ -(nval & 1)
                            elif nfn == 9 and nwt == 0:
                                nlon = (nval >> 1) ^ -(nval & 1)
                        lat = 1e-9 * (lat_off + granularity * nlat)
                        lon = 1e-9 * (lon_off + granularity * nlon)
                        if (bbox is None) or in_box(lat, lon):
                            nodes[nid] = (lat, lon)
                            if nkeys:
                                ntags = {strings[k]: strings[v] for k, v in zip(nkeys, nvals) if k < len(strings) and v < len(strings)}
                                if ntags:
                                    tagged_nodes.append((lat, lon, ntags))
                    elif fn == 3 and wt == 2:  # Way
                        keys, vals, refs = [], [], []
                        for wfn, wwt, wval in _iter_pb_fields(val):
                            if wfn == 2 and wwt == 2:
                                keys = _decode_packed_varints(wval, signed=False)
                            elif wfn == 3 and wwt == 2:
                                vals = _decode_packed_varints(wval, signed=False)
                            elif wfn == 8 and wwt == 2:
                                refs = _decode_packed_varints(wval, signed=True)
                        if len(refs) < 2 or not keys:
                            continue
                        tags = {strings[k]: strings[v] for k, v in zip(keys, vals) if k < len(strings) and v < len(strings)}
                        if "highway" in tags:
                            nrefs = []
                            cur = 0
                            any_in = (bbox is None)
                            for dr in refs:
                                cur += dr
                                nrefs.append(cur)
                                if not any_in and cur in nodes:
                                    any_in = True
                            if any_in:
                                ways.append((nrefs, tags))
    return nodes, ways, tagged_nodes


def parse_osm_pbf(pbf_path: Path) -> tuple[dict[int, tuple[float, float]], list[tuple[list[int], dict[str, str]]]]:
    nodes, ways, _ = parse_osm_pbf_full(pbf_path)
    return nodes, ways


def classify_osm_way(tags: dict[str, str]) -> tuple[int, bool, bool, bool, bool] | None:
    hw = tags.get("highway", "")
    if not hw or hw in ("pedestrian", "steps", "corridor", "elevator", "proposed", "construction"):
        return None
    if hw in ("footway", "path", "cycleway"):
        if tags.get("motorcycle") not in ("yes", "designated") and tags.get("motor_vehicle") not in ("yes", "designated"):
            return None

    no_moto = (
        hw in ("motorway", "motorway_link")
        or tags.get("motorcycle") == "no"
        or tags.get("motor_vehicle") == "no"
        or tags.get("access") == "no"
    )
    if hw in ("motorway", "motorway_link", "trunk", "trunk_link", "primary", "primary_link"):
        rclass = 3
    elif hw in ("secondary", "secondary_link", "tertiary", "tertiary_link"):
        rclass = 2
    elif hw in ("residential", "unclassified", "living_street"):
        rclass = 1
    else:
        rclass = 0

    oneway = tags.get("oneway") in ("yes", "1", "true") or tags.get("junction") == "roundabout"
    bridge = tags.get("bridge") not in (None, "", "no")
    tunnel = tags.get("tunnel") not in (None, "", "no")
    return rclass, oneway, bridge, tunnel, no_moto


def clip_segment_box(x0: float, y0: float, x1: float, y1: float,
                     xmin: float, ymin: float, xmax: float, ymax: float) -> tuple[float, float, float, float] | None:
    dx = x1 - x0
    dy = y1 - y0
    t0, t1 = 0.0, 1.0
    for p, q in ((-dx, x0 - xmin), (dx, xmax - x0), (-dy, y0 - ymin), (dy, ymax - y0)):
        if p == 0.0:
            if q < 0.0:
                return None
        else:
            r = q / p
            if p < 0.0:
                if r > t1:
                    return None
                if r > t0:
                    t0 = r
            else:
                if r < t0:
                    return None
                if r < t1:
                    t1 = r
    return (x0 + t0 * dx, y0 + t0 * dy, x0 + t1 * dx, y0 + t1 * dy)


def douglas_peucker_locked(pts: list[tuple[int, int]], eps: float, locked: set[int]) -> list[tuple[int, int]]:
    if len(pts) <= 2:
        return pts

    def _perp_dist(p, a, b) -> float:
        dx = b[0] - a[0]
        dy = b[1] - a[1]
        if dx == 0 and dy == 0:
            return math.hypot(p[0] - a[0], p[1] - a[1])
        return abs(dx * (a[1] - p[1]) - (a[0] - p[0]) * dy) / math.hypot(dx, dy)

    keep = [False] * len(pts)
    keep[0] = True
    keep[-1] = True
    for idx in locked:
        if 0 <= idx < len(pts):
            keep[idx] = True

    # Run DP between locked anchor points so intersections & tile boundaries never shift
    anchors = sorted(i for i, k in enumerate(keep) if k)
    for a_idx, b_idx in zip(anchors[:-1], anchors[1:]):
        stack = [(a_idx, b_idx)]
        while stack:
            i0, i1 = stack.pop()
            if i1 <= i0 + 1:
                continue
            best_d = -1.0
            best_i = -1
            for k in range(i0 + 1, i1):
                d = _perp_dist(pts[k], pts[i0], pts[i1])
                if d > best_d:
                    best_d = d
                    best_i = k
            if best_d > eps and best_i != -1:
                keep[best_i] = True
                stack.append((i0, best_i))
                stack.append((best_i, i1))

    return [p for p, k in zip(pts, keep) if k]


def _poly_len(pts: list[tuple[int, int]]) -> float:
    return sum(math.hypot(b[0] - a[0], b[1] - a[1]) for a, b in zip(pts[:-1], pts[1:]))


def clip_and_encode_tiles(ways_xy: list[dict]) -> dict[tuple[int, int], bytes]:
    # Count node degrees for junction preservation
    deg: dict[tuple[int, int], int] = defaultdict(int)
    for w in ways_xy:
        for p in w["pts"]:
            deg[p] += 1

    # Bucket clipped segments into exact 512-unit (256m) tiles
    tile_polys: dict[tuple[int, int], list[TilePolyline]] = defaultdict(list)
    tile_labels: dict[tuple[int, int], list[TileLabel]] = defaultdict(list)
    seen_labels: dict[tuple[int, int], set[str]] = defaultdict(set)

    for w in ways_xy:
        pts = w["pts"]
        if len(pts) < 2:
            continue
        locked = {i for i, p in enumerate(pts) if deg[p] > 1}
        simp = douglas_peucker_locked(pts, eps=1.5, locked=locked)  # 0.75m = 1.5 units

        # Map each segment to every intersecting tile [tx*512 .. tx*512+512]
        per_tile_segs: dict[tuple[int, int], list[tuple[tuple[int, int], tuple[int, int]]]] = defaultdict(list)
        for a, b in zip(simp[:-1], simp[1:]):
            tx0 = min(tile_index_of(a[0]), tile_index_of(b[0]))
            tx1 = max(tile_index_of(a[0]), tile_index_of(b[0]))
            ty0 = min(tile_index_of(a[1]), tile_index_of(b[1]))
            ty1 = max(tile_index_of(a[1]), tile_index_of(b[1]))
            for tx in range(tx0, tx1 + 1):
                for ty in range(ty0, ty1 + 1):
                    bx0, by0 = tx * 512, ty * 512
                    clipped = clip_segment_box(a[0], a[1], b[0], b[1], bx0, by0, bx0 + 512, by0 + 512)
                    if clipped is None:
                        continue
                    ca = (max(0, min(512, int(round(clipped[0] - bx0)))),
                          max(0, min(512, int(round(clipped[1] - by0)))))
                    cb = (max(0, min(512, int(round(clipped[2] - bx0)))),
                          max(0, min(512, int(round(clipped[3] - by0)))))
                    if ca != cb:
                        per_tile_segs[(tx, ty)].append((ca, cb))

        for tkey, segs in per_tile_segs.items():
            # Stitch consecutive segments into polylines
            chains: list[list[tuple[int, int]]] = []
            for sa, sb in segs:
                if chains and chains[-1][-1] == sa and len(chains[-1]) < 120:
                    chains[-1].append(sb)
                else:
                    chains.append([sa, sb])
            for ch in chains:
                tile_polys[tkey].append(TilePolyline(
                    road_class=w["class"],
                    oneway=w["oneway"],
                    bridge=w["bridge"],
                    tunnel=w["tunnel"],
                    no_moto=w["no_moto"],
                    pts=ch,
                ))
            name = w.get("name", "")
            if name and name not in seen_labels[tkey] and len(tile_labels[tkey]) < 8 and w["class"] >= 1:
                mid = chains[0][len(chains[0]) // 2]
                tile_labels[tkey].append(TileLabel(mid[0], mid[1], name))
                seen_labels[tkey].add(name)

    encoded: dict[tuple[int, int], bytes] = {}
    for tkey in sorted(tile_polys.keys()):
        tx, ty = tkey
        polys = tile_polys[tkey]
        labels = tile_labels[tkey]
        if len(polys) > 255:
            # Keep longest / highest-class 255 polylines so u8 poly_count never overflows
            polys = sorted(polys, key=lambda p: (0 if p.road_class == 0 else 1, _poly_len(p.pts)))[-255:]
        body = encode_tile_body(tx, ty, polys, labels)
        if len(body) > MAX_TILE_BODY_BYTES:
            labels = []
            body = encode_tile_body(tx, ty, polys, labels)
        if len(body) > MAX_TILE_BODY_BYTES:
            # Drop shortest class-0 alleys until fitting 3838B budget
            polys = sorted(polys, key=lambda p: (0 if p.road_class == 0 else 1, _poly_len(p.pts)))
            while len(body) > MAX_TILE_BODY_BYTES and polys:
                if polys[0].road_class == 0 or len(polys) > 4:
                    polys.pop(0)
                    body = encode_tile_body(tx, ty, polys, labels)
                else:
                    break
        if len(body) <= MAX_TILE_BODY_BYTES:
            encoded[tkey] = body
    return encoded


def write_mnav(out_path: Path, tiles: dict[tuple[int, int], bytes], dataset_ver: int = 20261217) -> dict:
    sorted_keys = sorted(tiles.keys())
    hdr_size = 24  # magic(4) + ver(4) + dataset_ver(4) + count(4) + index_off(4) + data_off(4)
    entry_size = 16  # i32 tx, i32 ty, u32 offset, u16 comp_len, u16 raw_len
    index_off = hdr_size
    data_off = index_off + len(sorted_keys) * entry_size

    index_buf = bytearray()
    data_buf = bytearray()
    raw_sizes = []
    comp_sizes = []

    for tx, ty in sorted_keys:
        raw = tiles[(tx, ty)]
        comp = deflate_raw_compress(raw)
        off = data_off + len(data_buf)
        data_buf.extend(comp)
        index_buf.extend(struct.pack("<iiIHH", tx, ty, off, len(comp), len(raw)))
        raw_sizes.append(len(raw))
        comp_sizes.append(len(comp))

    hdr = struct.pack("<4sIIIII", MNAV_MAGIC, MNAV_VERSION, dataset_ver, len(sorted_keys), index_off, data_off)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with open(out_path, "wb") as fp:
        fp.write(hdr)
        fp.write(index_buf)
        fp.write(data_buf)

    total_bytes = hdr_size + len(index_buf) + len(data_buf)
    raw_sorted = sorted(raw_sizes) or [0]
    p95 = raw_sorted[min(len(raw_sorted) - 1, int(0.95 * len(raw_sorted)))]
    return {
        "file_bytes": total_bytes,
        "tile_count": len(sorted_keys),
        "raw_avg": round(statistics.mean(raw_sizes), 1) if raw_sizes else 0,
        "raw_p95": p95,
        "raw_max": max(raw_sizes) if raw_sizes else 0,
        "comp_avg": round(statistics.mean(comp_sizes), 1) if comp_sizes else 0,
    }


class MnavReader:
    """Zero-copy mmap reader matching the iPhone alwaysMapped binary lookup design."""
    def __init__(self, path: Path) -> None:
        self._fp = open(path, "rb")
        self._mm = mmap.mmap(self._fp.fileno(), 0, access=mmap.ACCESS_READ)
        magic, ver, self.dataset_ver, self.tile_count, self.index_off, self.data_off = struct.unpack_from("<4sIIIII", self._mm, 0)
        if magic != MNAV_MAGIC or ver not in (MNAV_VERSION_ZSTD, MNAV_VERSION_DEFLATE):
            raise ValueError("Invalid .mnav header")
        self.version = ver
        self._keys: list[tuple[int, int]] = []
        self._entries: list[tuple[int, int, int]] = []
        for i in range(self.tile_count):
            tx, ty, off, clen, rlen = struct.unpack_from("<iiIHH", self._mm, self.index_off + i * 16)
            self._keys.append((tx, ty))
            self._entries.append((off, clen, rlen))

    def get_tile(self, tx: int, ty: int) -> bytes | None:
        idx = bisect.bisect_left(self._keys, (tx, ty))
        if idx < self.tile_count and self._keys[idx] == (tx, ty):
            off, clen, rlen = self._entries[idx]
            blob = self._mm[off:off + clen]
            raw = zstd_decompress(blob) if self.version == MNAV_VERSION_ZSTD else deflate_raw_decompress(blob)
            if len(raw) != rlen:
                raise ValueError("Corrupt .mnav tile length")
            return raw
        return None

    def close(self) -> None:
        self._mm.close()
        self._fp.close()


def generate_demo_hcmc_ways() -> list[dict]:
    """Generate realistic Saigon grid + narrow alleys + roundabout + bridge + tunnel + no_moto expressway."""
    lat0, lon0 = 10.7850, 106.7050
    cx, cy = latlon_to_units(lat0, lon0)
    ways = []

    def add_way(pts_rel: list[tuple[int, int]], rclass: int, name: str = "",
                oneway: bool = False, bridge: bool = False, tunnel: bool = False, no_moto: bool = False):
        ways.append({
            "pts": [(cx + dx, cy + dy) for dx, dy in pts_rel],
            "class": rclass,
            "oneway": oneway,
            "bridge": bridge,
            "tunnel": tunnel,
            "no_moto": no_moto,
            "name": name,
        })

    # Arterial: Đường Nguyễn Hữu Cảnh (SW -> NE across multiple tile boundaries)
    add_way([(-1200, -900), (-400, -300), (0, 0), (500, 380), (1100, 820)], 3, "Đường Nguyễn Hữu Cảnh", oneway=True)
    add_way([(-1200, -940), (-400, -340), (0, -40), (500, 340), (1100, 780)], 3, "Đ. Nguyễn Hữu Cảnh", oneway=True)

    # Secondary: Điện Biên Phủ & Tôn Đức Thắng
    add_way([(-1000, 200), (-200, 200), (400, 200), (1100, 200)], 2, "Đ. Điện Biên Phủ")
    add_way([(0, -1000), (0, -200), (0, 400), (0, 1000)], 2, "Đ. Tôn Đức Thắng")

    # Parallel narrow alleys 10m apart (20 units) for parallel-alley off-route test
    add_way([(120, -200), (120, 450), (360, 450)], 0, "Hẻm 285/12 CMT8")
    add_way([(142, -200), (142, 430), (360, 430)], 0, "Hẻm 285/14 Song Song")
    add_way([(-300, -120), (-300, 360), (220, 360)], 1, "Hẻm 123/4 Ấp…")

    # 4-exit Roundabout centered at (500, 380), radius 44 units (22m)
    rb_pts = []
    for k in range(17):
        ang = 2.0 * math.pi * k / 16.0
        rb_pts.append((int(round(500 + 44 * math.cos(ang))), int(round(380 + 44 * math.sin(ang)))))
    add_way(rb_pts, 2, "Vòng xoay Hàng Xanh", oneway=True)

    # Bridge & Tunnel & No-Moto Expressway
    add_way([(400, -600), (700, 100), (950, 650)], 3, "Cầu Thủ Thiêm", bridge=True)
    add_way([(-700, -600), (-150, -520), (350, -480)], 3, "Hầm Thủ Thiêm", tunnel=True)
    add_way([(-1000, 720), (0, 720), (1000, 720)], 3, "Cao tốc (Cấm XM)", oneway=True, no_moto=True)

    # Dense residential alley grid across 5x5 tiles (~1.3 km x 1.3 km)
    for gx in range(-900, 1000, 180):
        add_way([(gx, -800), (gx, 800)], 1 if (gx % 360 == 0) else 0, "")
    for gy in range(-800, 900, 160):
        add_way([(-900, gy), (900, gy)], 1 if (gy % 320 == 0) else 0, "")

    return ways


def parse_osm_speed_kmh(tags: dict[str, str]) -> tuple[int, int]:
    """Return (speed_limit_kmh, limit_flags). Returns (0, 0) when unknown (NEVER guess)."""
    raw = tags.get("maxspeed:motorcycle") or tags.get("maxspeed") or ""
    if not raw:
        return 0, 0
    s = raw.strip().lower()
    if s in ("vn:urban", "urban", "residential"):
        return 50, SIGN_LIMIT_RESIDENTIAL | SIGN_LIMIT_VERIFIED
    if s in ("vn:rural", "rural"):
        return 60, SIGN_LIMIT_VERIFIED
    m = re.match(r"^(\d+)", s)
    if not m:
        return 0, 0
    val = int(m.group(1))
    if "mph" in s:
        val = int(round(val * 1.60934))
    if not (10 <= val <= 130):
        return 0, 0
    flags = SIGN_LIMIT_VERIFIED
    if tags.get("zone:traffic") == "VN:urban" or val <= 50:
        flags |= SIGN_LIMIT_RESIDENTIAL
    return val, flags


def classify_osm_sign_node(tags: dict[str, str]) -> tuple[int, int] | None:
    """Map OSM node tags to (sign_type 1..7, value)."""
    hw = tags.get("highway", "")
    enf = tags.get("enforcement", "")
    if enf == "traffic_signals":
        return SIGN_CAM_RED_LIGHT, 0
    if hw == "speed_camera" or enf == "maxspeed":
        spd, _ = parse_osm_speed_kmh(tags)
        return SIGN_CAM_SPEED, spd
    if tags.get("traffic_sign") in ("VN:R.420", "city_limit"):
        return SIGN_ENTER_KDC, 50
    if tags.get("traffic_sign") in ("VN:R.421", "city_limit_end"):
        return SIGN_EXIT_KDC, 0
    if tags.get("railway") == "level_crossing":
        return SIGN_RAILWAY, 0
    if tags.get("motorcycle") == "no" or tags.get("traffic_sign") == "VN:P.104":
        return SIGN_NO_MOTO_AHEAD, 0
    if "traffic_calming" in tags or hw in ("bump", "mini_roundabout"):
        return SIGN_HAZARD_BUMP, 0
    return None


def load_extra_signs(extra_path: Path) -> tuple[list[dict], list[dict]]:
    """Load community/AI JSON or CSV signs into (speed_zones, alerts)."""
    zones: list[dict] = []
    alerts: list[dict] = []
    if not extra_path or not extra_path.exists():
        return zones, alerts
    if extra_path.suffix.lower() == ".csv":
        with open(extra_path, "r", encoding="utf-8", newline="") as fp:
            for row in csv.DictReader(fp):
                st = int(row.get("sign_type", row.get("type", 0)) or 0)
                val = int(row.get("value", 0) or 0)
                lat = float(row["lat"])
                lon = float(row["lon"])
                hdg = int(round(float(row.get("heading_deg", 65535) or 65535)))
                xu, yu = latlon_to_units(lat, lon)
                if 1 <= st <= 7:
                    alerts.append({"x": xu, "y": yu, "sign_type": st, "value": val, "heading_deg": hdg})
    else:
        data = json.loads(extra_path.read_text(encoding="utf-8"))
        for z in data.get("speed_zones", []):
            ax, ay = latlon_to_units(float(z["start_lat"]), float(z["start_lon"]))
            bx, by = latlon_to_units(float(z["end_lat"]), float(z["end_lon"]))
            fl = (SIGN_LIMIT_RESIDENTIAL if z.get("in_residential", False) else 0) | (SIGN_LIMIT_VERIFIED if z.get("verified", True) else 0)
            zones.append({"ax": ax, "ay": ay, "bx": bx, "by": by, "limit": int(z["speed_limit_kmh"]), "flags": fl})
        for a in data.get("alerts", []):
            xu, yu = latlon_to_units(float(a["lat"]), float(a["lon"]))
            alerts.append({
                "x": xu, "y": yu,
                "sign_type": int(a["sign_type"]),
                "value": int(a.get("value", 0)),
                "heading_deg": int(round(float(a.get("heading_deg", 65535)))),
            })
    return zones, alerts


def _parse_lane_tag(val: str | None) -> list[str]:
    if not val:
        return []
    return [part.strip().lower() for part in val.split("|")]


def _parse_turn_dirs(turn_token: str) -> list[str]:
    if not turn_token or turn_token == "none":
        return ["straight"]
    dirs: list[str] = []
    for tok in turn_token.split(";"):
        t = tok.strip()
        if t in ("through", "none"):
            d = "straight"
        elif t in ("left", "slight_left", "sharp_left", "merge_to_left"):
            d = "left"
        elif t in ("right", "slight_right", "sharp_right", "merge_to_right"):
            d = "right"
        elif t in ("reverse", "uturn"):
            d = "uturn"
        else:
            continue
        if d not in dirs:
            dirs.append(d)
    return dirs or ["straight"]


def _bearing_deg(lat1: float, lon1: float, lat2: float, lon2: float) -> float:
    cos_lat = math.cos(math.radians((lat1 + lat2) * 0.5))
    dx = (lon2 - lon1) * cos_lat
    dy = lat2 - lat1
    if dx == 0.0 and dy == 0.0:
        return 0.0
    return (math.degrees(math.atan2(dx, dy)) + 360.0) % 360.0


def _build_lane_list_for_dir(tags: dict[str, str], suffix: str) -> list[dict] | None:
    """Build MotoNav lane descriptors from explicit OSM restriction/bus tags; never guess from plain lanes=N."""
    def get_t(base: str) -> str | None:
        if suffix:
            return tags.get(f"{base}{suffix}") or tags.get(base)
        return tags.get(base)

    moto_v = _parse_lane_tag(get_t("motorcycle:lanes"))
    bus_v = _parse_lane_tag(get_t("bus:lanes"))
    psv_v = _parse_lane_tag(get_t("psv:lanes"))
    mv_v = _parse_lane_tag(get_t("motor_vehicle:lanes"))
    veh_v = _parse_lane_tag(get_t("vehicle:lanes"))
    acc_v = _parse_lane_tag(get_t("access:lanes"))
    # Must have at least one explicit vehicle/bus restriction tag
    if not any((moto_v, bus_v, psv_v, mv_v, veh_v, acc_v)):
        return None
    turn_v = _parse_lane_tag(get_t("turn:lanes"))
    n_lanes = max(len(x) for x in (moto_v, bus_v, psv_v, mv_v, veh_v, acc_v, turn_v))
    if n_lanes < 2 or n_lanes > 8:
        return None

    def at(arr: list[str], i: int) -> str:
        return arr[i] if i < len(arr) else ""

    lanes: list[dict] = []
    has_restriction = False
    for i in range(n_lanes):
        m = at(moto_v, i)
        b = at(bus_v, i)
        p = at(psv_v, i)
        mv = at(mv_v, i)
        v = at(veh_v, i)
        a = at(acc_v, i)
        dirs = _parse_turn_dirs(at(turn_v, i))

        moto_allowed = True
        moto_only = False
        is_brt = False
        if m in ("no", "forbidden"):
            moto_allowed = False
            has_restriction = True
        elif m in ("designated", "only"):
            moto_allowed = True
            moto_only = True
            has_restriction = True
        if b in ("designated", "yes") or p in ("designated", "yes"):
            if mv == "no" or v == "no" or a == "no" or m == "no":
                is_brt = True
                moto_allowed = False
                has_restriction = True
        if (mv == "no" or v == "no" or a == "no") and m not in ("yes", "designated", "only"):
            moto_allowed = False
            has_restriction = True

        lanes.append({
            "dirs": dirs,
            "moto": moto_allowed,
            "moto_only": moto_only,
            "recommended": moto_allowed,
            "brt": is_brt,
        })
    return lanes if has_restriction else None


def extract_osm_lanes_from_way(tags: dict[str, str], pts_ll: list[tuple[float, float]], way_id: int | str = 0) -> list[dict]:
    """Extract MotoNav lane segments from an OSM way only when explicit vehicle/bus lane tags exist."""
    if len(pts_ll) < 2:
        return []
    oneway = tags.get("oneway") in ("yes", "1", "true") or tags.get("junction") == "roundabout"
    road_name = tags.get("name", "")
    has_divider = tags.get("dual_carriageway") == "yes" or oneway
    out: list[dict] = []

    dirs_to_try: list[tuple[str, str, list[tuple[float, float]]]] = []
    if oneway:
        dirs_to_try.append(("fwd", "", pts_ll))
    else:
        has_dir_tags = any(k.endswith(":forward") or k.endswith(":backward") for k in tags)
        if has_dir_tags:
            dirs_to_try.append(("fwd", ":forward", pts_ll))
            dirs_to_try.append(("bwd", ":backward", list(reversed(pts_ll))))
        else:
            dirs_to_try.append(("fwd", "", pts_ll))
            dirs_to_try.append(("bwd", "", list(reversed(pts_ll))))

    for dir_label, suffix, ordered_pts in dirs_to_try:
        lanes = _build_lane_list_for_dir(tags, suffix)
        if not lanes:
            continue
        for idx, (p0, p1) in enumerate(zip(ordered_pts[:-1], ordered_pts[1:])):
            lat0, lon0 = p0
            lat1, lon1 = p1
            seg_len_m = math.hypot((lon1 - lon0) * math.cos(math.radians(lat0)), lat1 - lat0) * 111320.0
            if seg_len_m < 10.0:
                continue
            hdg = int(round(_bearing_deg(lat0, lon0, lat1, lon1))) % 360
            out.append({
                "id": f"osm_way_{way_id}_{dir_label}_{idx}",
                "road": road_name or f"OSM way {way_id}",
                "start_lat": round(lat0, 6),
                "start_lon": round(lon0, 6),
                "end_lat": round(lat1, 6),
                "end_lon": round(lon1, 6),
                "heading_deg": hdg,
                "heading_tol_deg": 40,
                "radius_m": 25,
                "warn_ahead_m": 100,
                "has_divider": has_divider,
                "source": "osm_lanes_tag",
                "lanes": lanes,
            })
    return out


def write_signs_bin(out_path: Path, speed_zones: list[dict], alerts: list[dict], dataset_ver: int = 20261217) -> dict:
    """
    Binary format MNSG v1 (Little-Endian):
      Header (16 B): magic[4]="MNSG" | u32 ver | u32 dataset_ver | u16 n_zones | u16 n_alerts
      Zone (20 B)  : i32 ax | i32 ay | i32 bx | i32 by | u8 limit_kmh | u8 flags | u16 rsv
      Alert (12 B) : i32 x | i32 y | u8 sign_type | u8 value | u16 heading_deg (65535=any)
    """
    if len(speed_zones) > 65535:
        raise ValueError(f"MNSG v1 speed_zones overflow u16: {len(speed_zones)} > 65535")
    if len(alerts) > 65535:
        raise ValueError(f"MNSG v1 alerts overflow u16: {len(alerts)} > 65535")
    hdr = struct.pack("<4sIIHH", MNSG_MAGIC, MNSG_VERSION, dataset_ver, len(speed_zones), len(alerts))
    buf = bytearray(hdr)
    for z in speed_zones:
        buf.extend(struct.pack("<iiiiBBH", z["ax"], z["ay"], z["bx"], z["by"], z["limit"] & 0xFF, z["flags"] & 0xFF, 0))
    for a in alerts:
        buf.extend(struct.pack("<iiBBH", a["x"], a["y"], a["sign_type"] & 0xFF, a["value"] & 0xFF, a.get("heading_deg", 65535) & 0xFFFF))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(bytes(buf))
    return {"file_bytes": len(buf), "speed_zones": len(speed_zones), "alerts": len(alerts)}


def merge_extra_into_signs_bin(
    base_bin: Path,
    extra_json: Path,
    out_bin: Path,
    dedup_m: float = 25.0,
    dataset_ver: int | None = None,
) -> dict:
    """Safely merge extra community/AI JSON signs into an existing MNSG v1 binary without losing OSM zones."""
    base = SignsReader(base_bin)
    zones = list(base.speed_zones)
    alerts = list(base.alerts)
    base_z_count = len(zones)
    base_a_count = len(alerts)

    extra_zones, extra_alerts = load_extra_signs(extra_json)
    zone_keys = {(z["ax"], z["ay"], z["bx"], z["by"], z["limit"]) for z in zones}
    added_zones = 0
    for z in extra_zones:
        key = (z["ax"], z["ay"], z["bx"], z["by"], z["limit"])
        if key not in zone_keys:
            zone_keys.add(key)
            zones.append(z)
            added_zones += 1

    # Spatial bucket for fast per-type deduplication (512 units ~ 240m in Hanoi)
    alert_buckets: dict[tuple[int, int, int], list[tuple[int, int]]] = defaultdict(list)
    for a in alerts:
        alert_buckets[(a["sign_type"], a["x"] >> 9, a["y"] >> 9)].append((a["x"], a["y"]))

    added_alerts = 0
    for a in extra_alerts:
        st = a["sign_type"]
        ax, ay = a["x"], a["y"]
        lat_rad = 2.0 * math.atan(math.exp((ay * 0.5) / 6378137.0)) - math.pi / 2.0
        m_per_unit = 0.5 * max(0.1, math.cos(lat_rad))
        thresh_u = dedup_m / m_per_unit
        thresh_u2 = thresh_u * thresh_u
        bx, by = ax >> 9, ay >> 9
        dup = False
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for ox, oy in alert_buckets.get((st, bx + dx, by + dy), ()):
                    if (ax - ox) ** 2 + (ay - oy) ** 2 <= thresh_u2:
                        dup = True
                        break
                if dup:
                    break
            if dup:
                break
        if not dup:
            alerts.append(a)
            alert_buckets[(st, bx, by)].append((ax, ay))
            added_alerts += 1

    ver = int(dataset_ver) if dataset_ver is not None else base.dataset_ver
    info = write_signs_bin(out_bin, zones, alerts, dataset_ver=ver)
    return {
        "base_zones": base_z_count,
        "added_zones": added_zones,
        "total_zones": len(zones),
        "base_alerts": base_a_count,
        "added_alerts": added_alerts,
        "total_alerts": len(alerts),
        "file_bytes": info["file_bytes"],
        "dataset_ver": ver,
    }


class SignsReader:
    def __init__(self, path: Path) -> None:
        raw = path.read_bytes()
        magic, ver, self.dataset_ver, n_zones, n_alerts = struct.unpack_from("<4sIIHH", raw, 0)
        if magic != MNSG_MAGIC or ver != MNSG_VERSION:
            raise ValueError("Invalid signs_city.bin header")
        pos = 16
        self.speed_zones: list[dict] = []
        for _ in range(n_zones):
            ax, ay, bx, by, lim, fl, _ = struct.unpack_from("<iiiiBBH", raw, pos)
            pos += 20
            self.speed_zones.append({"ax": ax, "ay": ay, "bx": bx, "by": by, "limit": lim, "flags": fl})
        self.alerts: list[dict] = []
        for _ in range(n_alerts):
            x, y, st, val, hdg = struct.unpack_from("<iiBBH", raw, pos)
            pos += 12
            self.alerts.append({"x": x, "y": y, "sign_type": st, "value": val, "heading_deg": hdg})


def generate_demo_signs() -> tuple[list[dict], list[dict]]:
    lat0, lon0 = 10.7850, 106.7050
    cx, cy = latlon_to_units(lat0, lon0)
    zones = [
        # Demo 50 km/h residential zone along main route south->north
        {"ax": cx, "ay": cy - 360, "bx": cx, "by": cy + 200, "limit": 50, "flags": SIGN_LIMIT_RESIDENTIAL | SIGN_LIMIT_VERIFIED},
    ]
    alerts = [
        {"x": cx, "y": cy - 180, "sign_type": SIGN_ENTER_KDC, "value": 50, "heading_deg": 0},
        {"x": cx, "y": cy + 60, "sign_type": SIGN_CAM_RED_LIGHT, "value": 0, "heading_deg": 0},
        {"x": cx + 120, "y": cy + 380, "sign_type": SIGN_HAZARD_BUMP, "value": 0, "heading_deg": 0},
    ]
    return zones, alerts


def extract_from_parsed(
    nodes: dict[int, tuple[float, float]],
    raw_ways: list[tuple[list[int], dict[str, str]]],
    tagged_nodes: list[tuple[float, float, dict[str, str]]],
    bbox: tuple[float, float, float, float] | None = None,
) -> tuple[list[dict], list[dict], list[dict]]:
    ways_xy: list[dict] = []
    zones: list[dict] = []
    alerts: list[dict] = []
    for refs, tags in raw_ways:
        cls = classify_osm_way(tags)
        if cls is None:
            continue
        rclass, oneway, bridge, tunnel, no_moto = cls
        chains: list[list[tuple[int, int]]] = []
        cur_pts: list[tuple[int, int]] = []
        for nid in refs:
            ll = nodes.get(nid)
            if ll is not None:
                cur_pts.append(latlon_to_units(ll[0], ll[1]))
            else:
                if len(cur_pts) >= 2:
                    chains.append(cur_pts)
                cur_pts = []
        if len(cur_pts) >= 2:
            chains.append(cur_pts)
        if not chains:
            continue
        lim, fl = parse_osm_speed_kmh(tags)
        for pts in chains:
            ways_xy.append({
                "pts": pts,
                "class": rclass,
                "oneway": oneway,
                "bridge": bridge,
                "tunnel": tunnel,
                "no_moto": no_moto,
                "name": tags.get("name", ""),
            })
            if lim > 0:
                for a, b in zip(pts[:-1], pts[1:]):
                    zones.append({"ax": a[0], "ay": a[1], "bx": b[0], "by": b[1], "limit": lim, "flags": fl})
    for lat, lon, tags in tagged_nodes:
        if bbox is not None and not (bbox[0] <= lat <= bbox[2] and bbox[1] <= lon <= bbox[3]):
            continue
        cls = classify_osm_sign_node(tags)
        if cls is not None:
            xu, yu = latlon_to_units(lat, lon)
            alerts.append({"x": xu, "y": yu, "sign_type": cls[0], "value": cls[1], "heading_deg": 65535})
    return ways_xy, zones, alerts


def build_signs_from_pbf(pbf_path: Path, bbox: tuple[float, float, float, float] | None = None) -> tuple[list[dict], list[dict]]:
    nodes, raw_ways, tagged_nodes = parse_osm_pbf_full(pbf_path, bbox=bbox)
    _, zones, alerts = extract_from_parsed(nodes, raw_ways, tagged_nodes, bbox=bbox)
    return zones, alerts


def build_from_pbf(pbf_path: Path, bbox: tuple[float, float, float, float] | None = None) -> list[dict]:
    nodes, raw_ways, tagged_nodes = parse_osm_pbf_full(pbf_path, bbox=bbox)
    ways_xy, _, _ = extract_from_parsed(nodes, raw_ways, tagged_nodes, bbox=bbox)
    return ways_xy


def main():
    parser = argparse.ArgumentParser(description="Build MotoNav .mnav offline tile archive + signs_city.bin")
    parser.add_argument("--pbf", default="", help="Input .osm.pbf file path")
    parser.add_argument("--bbox", default="", help="Optional min_lat,min_lon,max_lat,max_lon crop filter")
    parser.add_argument("--demo", action="store_true", help="Generate synthetic HCMC test city")
    parser.add_argument("--out", default=str(Path(__file__).resolve().parents[1] / "tests" / "out" / "hcmc_demo.mnav"))
    parser.add_argument("--signs-out", default="", help="Output signs_city.bin path (default: beside --out)")
    parser.add_argument("--extra-signs", default="", help="Optional CSV/JSON community/AI traffic signs to merge")
    parser.add_argument("--lanes-out", default="", help="Optional JSON path to export explicit OSM vehicle/bus lane segments")
    parser.add_argument("--stats", action="store_true", help="Benchmark mmap lookup latency")
    args = parser.parse_args()

    bbox: tuple[float, float, float, float] | None = None
    if args.bbox:
        parts = [float(x.strip()) for x in args.bbox.split(",")]
        if len(parts) != 4:
            raise ValueError("--bbox must be min_lat,min_lon,max_lat,max_lon")
        bbox = (parts[0], parts[1], parts[2], parts[3])

    t0 = time.perf_counter()
    if args.pbf:
        pbf_p = Path(args.pbf)
        nodes, raw_ways, tagged_nodes = parse_osm_pbf_full(pbf_p, bbox=bbox)
        ways_xy, zones, alerts = extract_from_parsed(nodes, raw_ways, tagged_nodes, bbox=bbox)
        if args.lanes_out:
            lane_segs: list[dict] = []
            for wi, (refs, tags) in enumerate(raw_ways):
                pts_ll = [nodes[nid] for nid in refs if nid in nodes]
                lane_segs.extend(extract_osm_lanes_from_way(tags, pts_ll, way_id=wi))
            lanes_path = Path(args.lanes_out)
            lanes_path.parent.mkdir(parents=True, exist_ok=True)
            lanes_path.write_text(
                json.dumps({
                    "schema_version": 1,
                    "note": "Extracted from explicit OSM lane restriction tags",
                    "segments": lane_segs,
                }, ensure_ascii=False, indent=2),
                encoding="utf-8",
            )
            print(f"Built {lanes_path}: {len(lane_segs)} lane segments")
    else:
        ways_xy = generate_demo_hcmc_ways()
        zones, alerts = generate_demo_signs()

    if args.extra_signs:
        ez, ea = load_extra_signs(Path(args.extra_signs))
        zones.extend(ez)
        alerts.extend(ea)

    tiles = clip_and_encode_tiles(ways_xy)
    if bbox is not None:
        bx0, by0 = latlon_to_units(bbox[0], bbox[1])
        bx1, by1 = latlon_to_units(bbox[2], bbox[3])
        tx0, ty0 = tile_index_of(bx0), tile_index_of(by0)
        tx1, ty1 = tile_index_of(bx1), tile_index_of(by1)
        tiles = {k: v for k, v in tiles.items() if (tx0 <= k[0] <= tx1 and ty0 <= k[1] <= ty1)}
    out_path = Path(args.out)
    stats = write_mnav(out_path, tiles)
    signs_path = Path(args.signs_out) if args.signs_out else (out_path.parent / "signs_city.bin")
    sign_stats = write_signs_bin(signs_path, zones, alerts)
    dt_ms = (time.perf_counter() - t0) * 1000.0
    print(f"Built {out_path} in {dt_ms:.1f} ms: {stats}")
    print(f"Built {signs_path}: {sign_stats}")

    if args.stats and tiles:
        reader = MnavReader(out_path)
        keys = list(tiles.keys())
        t1 = time.perf_counter()
        for k in keys * 20:
            raw = reader.get_tile(k[0], k[1])
            assert raw is not None
        avg_us = ((time.perf_counter() - t1) * 1e6) / (len(keys) * 20)
        print(f"MnavReader mmap+zstd avg lookup: {avg_us:.1f} us/tile")
        reader.close()


if __name__ == "__main__":
    main()
