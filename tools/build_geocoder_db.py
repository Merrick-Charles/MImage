#!/usr/bin/env python3
"""Build MImageNew/Map/geocoder.db purely from Python standard library.

Sources (cached in system temp directory outside the repository):
  - China province/city/county polygons: Aliyun DataV GeoAtlas v3
  - Global populated places & country names: GeoNames cities15000 + countryInfo

Output SQLite schema (WGS-84, little-endian polygon BLOBs, R-Tree indexed):
  - admin_regions + admin_rtree
  - global_places + global_rtree
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import math
import os
import re
import sqlite3
import struct
import sys
import tempfile
import time
import urllib.error
import urllib.request
import zipfile
from pathlib import Path
from typing import Iterable

DATAV_BASE_URL = "https://geo.datav.aliyun.com/areas_v3/bound"
CITIES15000_URL = "https://download.geonames.org/export/dump/cities15000.zip"
COUNTRY_INFO_URL = "https://download.geonames.org/export/dump/countryInfo.txt"

TIANANMEN_WGS84 = (116.3913, 39.9073)
TIANANMEN_GCJ02 = (116.3975, 39.9087)
CHINA_BOX = (18.0, 54.0, 73.0, 135.5)  # min_lat, max_lat, min_lon, max_lon

PROVINCE_SUFFIXES = (
    "特别行政区",
    "维吾尔自治区",
    "壮族自治区",
    "回族自治区",
    "自治区",
    "省",
    "市",
)
CITY_SUFFIXES = ("地区", "市")
PLACEHOLDER_ADMIN_NAMES = {
    "市辖区",
    "县",
    "省直辖县级行政区划",
    "自治区直辖县级行政区划",
}
MUNICIPALITY_PROVINCES = {"北京", "天津", "上海", "重庆"}
EXCLUDED_GLOBAL_COUNTRIES = {"CN", "HK", "MO", "TW"}
EXCLUDED_GEONAMES_FCODES = {"PPLX", "PPLQ", "PPLH", "PPLW"}

HAN_ALIAS_RE = re.compile(r"^[\u4e00-\u9fff·•]+$")

# Supplemental Simplified Chinese aliases for major global cities when GeoNames
# alternatenames only provides Traditional forms or omits common Chinese names.
EXTRA_ZH_ALIASES: dict[str, tuple[str, ...]] = {
    "New York City": ("纽约", "纽约市"),
    "Los Angeles": ("洛杉矶",),
    "San Francisco": ("旧金山", "三藩市"),
    "Chicago": ("芝加哥",),
    "Boston": ("波士顿",),
    "Seattle": ("西雅图",),
    "Washington": ("华盛顿",),
    "Honolulu": ("檀香山", "火奴鲁鲁"),
    "Vancouver": ("温哥华",),
    "Toronto": ("多伦多",),
    "Melbourne": ("墨尔本",),
    "Auckland": ("奥克兰",),
    "Zurich": ("苏黎世",),
    "Geneva": ("日内瓦",),
    "Vienna": ("维也纳",),
    "Munich": ("慕尼黑",),
    "Frankfurt am Main": ("法兰克福",),
    "Rome": ("罗马",),
    "Milan": ("米兰",),
    "Venice": ("威尼斯",),
    "Florence": ("佛罗伦萨",),
    "Madrid": ("马德里",),
    "Barcelona": ("巴塞罗那",),
    "Amsterdam": ("阿姆斯特丹",),
    "Brussels": ("布鲁塞尔",),
    "Prague": ("布拉格",),
    "Athens": ("雅典",),
    "Lisbon": ("里斯本",),
    "Edinburgh": ("爱丁堡",),
    "Dublin": ("都柏林",),
    "Chiang Mai": ("清迈",),
    "Phuket": ("普吉", "普吉岛"),
    "Kuala Lumpur": ("吉隆坡",),
    "Dubai": ("迪拜",),
    "Abu Dhabi": ("阿布扎比",),
    "Sapporo": ("札幌",),
    "Fukuoka": ("福冈",),
    "Nagoya": ("名古屋",),
    "Nara": ("奈良",),
    "Busan": ("釜山",),
    "Jeju City": ("济州", "济州市"),
}

_PI = math.pi
_GCJ_A = 6378245.0
_GCJ_EE = 0.00669342162296594323


def _transform_lat(x: float, y: float) -> float:
    ret = (
        -100.0
        + 2.0 * x
        + 3.0 * y
        + 0.2 * y * y
        + 0.1 * x * y
        + 0.2 * math.sqrt(abs(x))
    )
    ret += (20.0 * math.sin(6.0 * x * _PI) + 20.0 * math.sin(2.0 * x * _PI)) * 2.0 / 3.0
    ret += (20.0 * math.sin(y * _PI) + 40.0 * math.sin(y / 3.0 * _PI)) * 2.0 / 3.0
    ret += (160.0 * math.sin(y / 12.0 * _PI) + 320.0 * math.sin(y * _PI / 30.0)) * 2.0 / 3.0
    return ret


def _transform_lon(x: float, y: float) -> float:
    ret = (
        300.0
        + x
        + 2.0 * y
        + 0.1 * x * x
        + 0.1 * x * y
        + 0.1 * math.sqrt(abs(x))
    )
    ret += (20.0 * math.sin(6.0 * x * _PI) + 20.0 * math.sin(2.0 * x * _PI)) * 2.0 / 3.0
    ret += (20.0 * math.sin(x * _PI) + 40.0 * math.sin(x / 3.0 * _PI)) * 2.0 / 3.0
    ret += (150.0 * math.sin(x / 12.0 * _PI) + 300.0 * math.sin(x / 30.0 * _PI)) * 2.0 / 3.0
    return ret


def out_of_china(lon: float, lat: float) -> bool:
    return lon < 72.004 or lon > 137.8347 or lat < 0.8293 or lat > 55.8271


def wgs84_to_gcj02(lon: float, lat: float) -> tuple[float, float]:
    if out_of_china(lon, lat):
        return lon, lat
    dlat = _transform_lat(lon - 105.0, lat - 35.0)
    dlon = _transform_lon(lon - 105.0, lat - 35.0)
    radlat = lat / 180.0 * _PI
    magic = math.sin(radlat)
    magic = 1.0 - _GCJ_EE * magic * magic
    sqrtmagic = math.sqrt(magic)
    dlat = (dlat * 180.0) / ((_GCJ_A * (1.0 - _GCJ_EE)) / (magic * sqrtmagic) * _PI)
    dlon = (dlon * 180.0) / (_GCJ_A / sqrtmagic * math.cos(radlat) * _PI)
    return lon + dlon, lat + dlat


def gcj02_to_wgs84(lon: float, lat: float) -> tuple[float, float]:
    if out_of_china(lon, lat):
        return lon, lat
    w_lon, w_lat = lon, lat
    for _ in range(5):
        g_lon, g_lat = wgs84_to_gcj02(w_lon, w_lat)
        w_lon += lon - g_lon
        w_lat += lat - g_lat
    return w_lon, w_lat


def fetch_url_cached(
    url: str,
    cache_path: Path,
    retries: int = 4,
    allow_404: bool = False,
) -> bytes | None:
    if cache_path.exists():
        raw = cache_path.read_bytes()
        if allow_404 and raw == b"__HTTP_404__":
            return None
        return raw

    cache_path.parent.mkdir(parents=True, exist_ok=True)
    last_err: Exception | None = None
    for attempt in range(retries):
        try:
            req = urllib.request.Request(
                url,
                headers={"User-Agent": "Mozilla/5.0 MImageNew-GeoBuilder/1.0"},
            )
            with urllib.request.urlopen(req, timeout=45) as resp:
                data = resp.read()
            tmp_path = cache_path.with_suffix(cache_path.suffix + ".part")
            tmp_path.write_bytes(data)
            os.replace(tmp_path, cache_path)
            return data
        except urllib.error.HTTPError as err:
            if allow_404 and err.code == 404:
                cache_path.write_bytes(b"__HTTP_404__")
                return None
            last_err = err
        except Exception as err:  # noqa: BLE001 - retry transient network/TLS glitches
            last_err = err
        time.sleep(0.6 * (attempt + 1))
    raise RuntimeError(f"Failed downloading {url}: {last_err}")


def fetch_datav_json(adcode: str | int, cache_dir: Path, allow_404: bool = True) -> dict | None:
    path = cache_dir / "datav" / f"{adcode}_full.json"
    raw = fetch_url_cached(
        f"{DATAV_BASE_URL}/{adcode}_full.json",
        path,
        allow_404=allow_404,
    )
    if raw is None:
        return None
    return json.loads(raw.decode("utf-8"))


def point_in_rings(lon: float, lat: float, rings: Iterable[list[tuple[float, float]]]) -> bool:
    inside = False
    for ring in rings:
        n = len(ring)
        if n < 3:
            continue
        for i in range(n - 1):
            x1, y1 = ring[i]
            x2, y2 = ring[i + 1]
            if ((y1 > lat) != (y2 > lat)) and (
                lon < (x2 - x1) * (lat - y1) / (y2 - y1) + x1
            ):
                inside = not inside
    return inside


def point_in_polygons(
    lon: float,
    lat: float,
    polygons: list[list[list[tuple[float, float]]]],
) -> bool:
    return any(point_in_rings(lon, lat, poly) for poly in polygons)


def _feature_raw_polygons(geometry: dict) -> list[list[list[tuple[float, float]]]]:
    gtype = geometry.get("type")
    coords = geometry.get("coordinates") or []
    if gtype == "Polygon":
        raw_polys = [coords]
    elif gtype == "MultiPolygon":
        raw_polys = coords
    else:
        return []
    out: list[list[list[tuple[float, float]]]] = []
    for poly in raw_polys:
        rings: list[list[tuple[float, float]]] = []
        for ring in poly:
            pts = [(float(p[0]), float(p[1])) for p in ring]
            if len(pts) >= 3:
                if pts[0] != pts[-1]:
                    pts.append(pts[0])
                rings.append(pts)
        if rings:
            out.append(rings)
    return out


def detect_datav_gcj02(beijing_fc: dict) -> bool:
    """Measure datum shift on Beijing Dongcheng/Xicheng against Tiananmen WGS-84 vs GCJ-02."""
    dongcheng = None
    xicheng = None
    for feat in beijing_fc.get("features", []):
        adcode = str(feat.get("properties", {}).get("adcode", ""))
        if adcode == "110101":
            dongcheng = feat
        elif adcode == "110102":
            xicheng = feat

    if not dongcheng or not xicheng:
        raise RuntimeError("Beijing 110000_full.json missing 110101/110102 for datum verification")

    dc_polys = _feature_raw_polygons(dongcheng["geometry"])
    xc_polys = _feature_raw_polygons(xicheng["geometry"])

    gcj_in_dc = point_in_polygons(TIANANMEN_GCJ02[0], TIANANMEN_GCJ02[1], dc_polys)
    wgs_in_dc = point_in_polygons(TIANANMEN_WGS84[0], TIANANMEN_WGS84[1], dc_polys)
    wgs_in_xc = point_in_polygons(TIANANMEN_WGS84[0], TIANANMEN_WGS84[1], xc_polys)

    dc_center = dongcheng["properties"].get("center") or [0.0, 0.0]
    dc_center_wgs = gcj02_to_wgs84(float(dc_center[0]), float(dc_center[1]))
    shift_lon = float(dc_center[0]) - dc_center_wgs[0]
    shift_lat = float(dc_center[1]) - dc_center_wgs[1]

    is_gcj02 = gcj_in_dc and not wgs_in_dc and wgs_in_xc
    print(
        f"[Datum] Tiananmen GCJ-02 in Dongcheng={gcj_in_dc}, "
        f"WGS-84 in Dongcheng={wgs_in_dc}, WGS-84 in Xicheng={wgs_in_xc}"
    )
    print(
        f"[Datum] Dongcheng center raw=({dc_center[0]:.6f}, {dc_center[1]:.6f}) -> "
        f"WGS-84=({dc_center_wgs[0]:.6f}, {dc_center_wgs[1]:.6f}), "
        f"measured shift dlon={shift_lon:+.6f} deg, dlat={shift_lat:+.6f} deg "
        f"-> datum={'GCJ-02 (converting to WGS-84)' if is_gcj02 else 'WGS-84'}"
    )
    return is_gcj02


def point_segment_dist_sq(
    px: float,
    py: float,
    ax: float,
    ay: float,
    bx: float,
    by: float,
) -> float:
    dx = bx - ax
    dy = by - ay
    len_sq = dx * dx + dy * dy
    if len_sq == 0.0:
        return (px - ax) ** 2 + (py - ay) ** 2
    t = ((px - ax) * dx + (py - ay) * dy) / len_sq
    if t < 0.0:
        t = 0.0
    elif t > 1.0:
        t = 1.0
    cx = ax + t * dx
    cy = ay + t * dy
    return (px - cx) ** 2 + (py - cy) ** 2


def douglas_peucker_open(
    pts: list[tuple[float, float]],
    tol: float,
) -> list[tuple[float, float]]:
    n = len(pts)
    if n <= 2 or tol <= 0.0:
        return list(pts)
    tol_sq = tol * tol
    keep = [False] * n
    keep[0] = True
    keep[-1] = True
    stack = [(0, n - 1)]
    while stack:
        start, end = stack.pop()
        if end - start <= 1:
            continue
        ax, ay = pts[start]
        bx, by = pts[end]
        max_d = -1.0
        max_i = -1
        for i in range(start + 1, end):
            d = point_segment_dist_sq(pts[i][0], pts[i][1], ax, ay, bx, by)
            if d > max_d:
                max_d = d
                max_i = i
        if max_d > tol_sq and max_i != -1:
            keep[max_i] = True
            stack.append((start, max_i))
            stack.append((max_i, end))
    return [pts[i] for i in range(n) if keep[i]]


def simplify_closed_ring(
    raw_ring: list,
    tol: float,
    convert_gcj: bool,
) -> list[tuple[float, float]] | None:
    pts: list[tuple[float, float]] = []
    for p in raw_ring:
        x, y = float(p[0]), float(p[1])
        if convert_gcj:
            x, y = gcj02_to_wgs84(x, y)
        if not pts or abs(x - pts[-1][0]) > 1e-11 or abs(y - pts[-1][1]) > 1e-11:
            pts.append((x, y))
    if (
        len(pts) >= 2
        and abs(pts[0][0] - pts[-1][0]) <= 1e-11
        and abs(pts[0][1] - pts[-1][1]) <= 1e-11
    ):
        pts.pop()
    if len(pts) < 3:
        return None
    if len(pts) <= 4:
        closed = pts + [pts[0]]
        return closed if ring_abs_area(closed) > 0.0 else None

    x0, y0 = pts[0]
    far_idx = max(
        range(1, len(pts)),
        key=lambda i: (pts[i][0] - x0) ** 2 + (pts[i][1] - y0) ** 2,
    )
    for cur_tol in (tol, tol * 0.25, tol * 0.05, 0.0):
        part1 = douglas_peucker_open(pts[: far_idx + 1], cur_tol)
        part2 = douglas_peucker_open(pts[far_idx:] + [pts[0]], cur_tol)
        merged = part1[:-1] + part2[:-1]
        if len(merged) >= 3:
            closed = merged + [merged[0]]
            if ring_abs_area(closed) > 0.0:
                return closed
    fallback = pts + [pts[0]]
    return fallback if ring_abs_area(fallback) > 0.0 else None


def ring_abs_area(ring: list[tuple[float, float]]) -> float:
    area = 0.0
    for i in range(len(ring) - 1):
        x1, y1 = ring[i]
        x2, y2 = ring[i + 1]
        area += x1 * y2 - x2 * y1
    return abs(area) * 0.5


def simplify_geometry_wgs84(
    geometry: dict,
    tol: float,
    convert_gcj: bool,
) -> list[list[list[tuple[float, float]]]]:
    gtype = geometry.get("type")
    coords = geometry.get("coordinates") or []
    if gtype == "Polygon":
        raw_polys = [coords]
    elif gtype == "MultiPolygon":
        raw_polys = coords
    else:
        return []

    out: list[list[list[tuple[float, float]]]] = []
    for raw_poly in raw_polys:
        if not raw_poly:
            continue
        outer = simplify_closed_ring(raw_poly[0], tol, convert_gcj)
        if not outer or len(outer) < 4:
            continue
        rings = [outer]
        for raw_hole in raw_poly[1:]:
            hole = simplify_closed_ring(raw_hole, tol, convert_gcj)
            if hole and len(hole) >= 4:
                rings.append(hole)
        out.append(rings)
    return out


def compute_polygons_stats(
    polys: list[list[list[tuple[float, float]]]],
) -> tuple[float, float, float, float, float]:
    min_lon = float("inf")
    max_lon = float("-inf")
    min_lat = float("inf")
    max_lat = float("-inf")
    total_area = 0.0
    for rings in polys:
        for ring in rings:
            for x, y in ring:
                if x < min_lon:
                    min_lon = x
                if x > max_lon:
                    max_lon = x
                if y < min_lat:
                    min_lat = y
                if y > max_lat:
                    max_lat = y
        poly_area = ring_abs_area(rings[0])
        for hole in rings[1:]:
            poly_area -= ring_abs_area(hole)
        total_area += max(poly_area, 0.0)
    return min_lon, max_lon, min_lat, max_lat, max(total_area, 1e-10)


def pack_polygons_blob(polys: list[list[list[tuple[float, float]]]]) -> bytes:
    """Pack MultiPolygon rings in little-endian binary format.

    Layout: <I polyCount, per polygon <I ringCount, per ring <I ptCount followed by
    ptCount * (<d lon, <d lat). Because headers are 4-byte uint32s, double payloads sit at
    4-byte alignment; C++ deserializers MUST read doubles via std::memcpy rather than casts.
    Invariants: polyCount >= 1, ringCount >= 1, ptCount >= 4, closed non-zero-area rings.
    """
    chunks = [struct.pack("<I", len(polys))]
    for rings in polys:
        chunks.append(struct.pack("<I", len(rings)))
        for ring in rings:
            chunks.append(struct.pack("<I", len(ring)))
            flat = [coord for pt in ring for coord in pt]
            chunks.append(struct.pack(f"<{len(flat)}d", *flat))
    return b"".join(chunks)


def unpack_polygons_blob(blob: bytes) -> list[list[list[tuple[float, float]]]]:
    offset = 0
    total_len = len(blob)
    if offset + 4 > total_len:
        raise ValueError("Truncated polygon BLOB header")
    (poly_count,) = struct.unpack_from("<I", blob, offset)
    offset += 4
    polys: list[list[list[tuple[float, float]]]] = []
    for _ in range(poly_count):
        if offset + 4 > total_len:
            raise ValueError("Truncated ring_count in polygon BLOB")
        (ring_count,) = struct.unpack_from("<I", blob, offset)
        offset += 4
        if ring_count < 1:
            raise ValueError("Polygon has zero rings")
        rings: list[list[tuple[float, float]]] = []
        for _ in range(ring_count):
            if offset + 4 > total_len:
                raise ValueError("Truncated pt_count in polygon BLOB")
            (pt_count,) = struct.unpack_from("<I", blob, offset)
            offset += 4
            if pt_count < 4:
                raise ValueError(f"Ring has < 4 vertices ({pt_count})")
            byte_len = pt_count * 16
            if offset + byte_len > total_len:
                raise ValueError("Truncated coordinate pairs in polygon BLOB")
            coords = struct.unpack_from(f"<{pt_count * 2}d", blob, offset)
            offset += byte_len
            ring = [(coords[i], coords[i + 1]) for i in range(0, pt_count * 2, 2)]
            if ring[0] != ring[-1]:
                raise ValueError("Ring is not closed")
            rings.append(ring)
        polys.append(rings)
    if offset != total_len:
        raise ValueError(f"Trailing bytes in polygon BLOB: {total_len - offset}")
    return polys


def clean_province_name(name: str) -> str:
    for suffix in PROVINCE_SUFFIXES:
        if name.endswith(suffix) and len(name) > len(suffix):
            return name[: -len(suffix)]
    return name


def clean_city_name(name: str) -> str:
    for suffix in CITY_SUFFIXES:
        if name.endswith(suffix) and len(name) - len(suffix) >= 2:
            return name[: -len(suffix)]
    return name


def format_china_fields(
    level: int,
    province_raw: str,
    city_raw: str,
    district_raw: str,
) -> tuple[str, str, str, str]:
    province = clean_province_name(province_raw.strip())
    city = ""
    raw_district = district_raw.strip()
    district = "" if raw_district in PLACEHOLDER_ADMIN_NAMES else raw_district

    if level == 1:
        pass
    elif province in MUNICIPALITY_PROVINCES:
        city = province
    elif city_raw:
        raw_city = city_raw.strip()
        if raw_city in PLACEHOLDER_ADMIN_NAMES:
            raw_city = ""
        if raw_city.endswith(("县", "林区")) and not district:
            # Hainan province-governed counties & Shennongjia appear under level=city in DataV.
            district = raw_city
        elif raw_city:
            cleaned = clean_city_name(raw_city)
            # Keep "吉林市" distinct from province "吉林"
            city = raw_city if cleaned == province else cleaned

    parts: list[str] = []
    for part in (province, city, district):
        if part and part not in parts:
            parts.append(part)
    display_name = " ".join(parts)
    return province, city, district, display_name


def _make_admin_record(
    feature: dict,
    level: int,
    province_raw: str,
    city_raw: str,
    district_raw: str,
    simplify_tol: float,
    convert_gcj: bool,
) -> tuple | None:
    props = feature.get("properties") or {}
    adcode = str(props.get("adcode", "")).strip()
    if not adcode:
        return None
    polys = simplify_geometry_wgs84(feature.get("geometry") or {}, simplify_tol, convert_gcj)
    if not polys:
        return None
    min_lon, max_lon, min_lat, max_lat, area_deg2 = compute_polygons_stats(polys)

    center = props.get("center") or props.get("centroid")
    if center and len(center) >= 2:
        c_lon, c_lat = float(center[0]), float(center[1])
        if convert_gcj:
            c_lon, c_lat = gcj02_to_wgs84(c_lon, c_lat)
    else:
        c_lon = (min_lon + max_lon) * 0.5
        c_lat = (min_lat + max_lat) * 0.5

    province, city, district, display_name = format_china_fields(
        level, province_raw, city_raw, district_raw
    )
    blob = pack_polygons_blob(polys)
    return (
        adcode,
        level,
        province,
        city,
        district,
        display_name,
        min_lon,
        max_lon,
        min_lat,
        max_lat,
        c_lon,
        c_lat,
        area_deg2,
        blob,
    )


def build_admin_regions(
    cache_dir: Path,
    simplify_tol: float,
    max_workers: int = 8,
) -> list[tuple]:
    print("[China] Fetching 100000_full.json hierarchy...")
    country_fc = fetch_datav_json("100000", cache_dir, allow_404=False)
    if not country_fc:
        raise RuntimeError("Empty 100000_full.json")

    provinces = [
        f
        for f in country_fc.get("features", [])
        if (f.get("properties") or {}).get("name")
        and (f.get("properties") or {}).get("level") == "province"
        and not str((f.get("properties") or {}).get("adcode", "")).endswith("_JD")
    ]

    prov_sub: dict[str, dict | None] = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=max_workers) as pool:
        future_map = {
            pool.submit(
                fetch_datav_json,
                str(f["properties"]["adcode"]),
                cache_dir,
                True,
            ): str(f["properties"]["adcode"])
            for f in provinces
            if (f["properties"].get("childrenNum") or 0) > 0
        }
        for fut in concurrent.futures.as_completed(future_map):
            prov_sub[future_map[fut]] = fut.result()

    beijing_fc = prov_sub.get("110000")
    if not beijing_fc:
        raise RuntimeError("Missing 110000_full.json")
    convert_gcj = detect_datav_gcj02(beijing_fc)

    city_jobs: list[str] = []
    for pf in provinces:
        pad = str(pf["properties"]["adcode"])
        sub = prov_sub.get(pad)
        if not sub:
            continue
        for cf in sub.get("features", []):
            cp = cf.get("properties") or {}
            if (
                cp.get("name")
                and cp.get("level") == "city"
                and (cp.get("childrenNum") or 0) > 0
            ):
                city_jobs.append(str(cp["adcode"]))

    city_sub: dict[str, dict | None] = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=max_workers) as pool:
        future_map = {
            pool.submit(fetch_datav_json, cad, cache_dir, True): cad for cad in city_jobs
        }
        for fut in concurrent.futures.as_completed(future_map):
            city_sub[future_map[fut]] = fut.result()

    level3_rows: list[tuple] = []
    level2_rows: list[tuple] = []
    level1_rows: list[tuple] = []
    seen_adcodes: set[str] = set()

    def add_unique(target: list[tuple], rec: tuple | None) -> None:
        if rec and rec[0] not in seen_adcodes:
            seen_adcodes.add(rec[0])
            target.append(rec)

    for pf in provinces:
        pp = pf["properties"]
        pad = str(pp["adcode"])
        pname = str(pp["name"])
        sub = prov_sub.get(pad)
        sub_features = [
            f
            for f in (sub.get("features", []) if sub else [])
            if (f.get("properties") or {}).get("name")
        ]
        if not sub_features:
            # Province without children (e.g., Taiwan 710000) -> keep highest available leaf level 1
            add_unique(
                level1_rows,
                _make_admin_record(pf, 1, pname, "", "", simplify_tol, convert_gcj),
            )
            continue

        for cf in sub_features:
            cp = cf["properties"]
            cad = str(cp["adcode"])
            cname = str(cp["name"])
            clevel = cp.get("level")
            if clevel == "district":
                add_unique(
                    level3_rows,
                    _make_admin_record(cf, 3, pname, "", cname, simplify_tol, convert_gcj),
                )
            elif clevel == "city":
                # Keep level-2 prefecture polygon (both leaf cities like Dongguan/Zhongshan
                # and parent prefecture cities as seam fallback below level-3 districts).
                add_unique(
                    level2_rows,
                    _make_admin_record(cf, 2, pname, cname, "", simplify_tol, convert_gcj),
                )
                csub = city_sub.get(cad)
                csub_features = [
                    f
                    for f in (csub.get("features", []) if csub else [])
                    if (f.get("properties") or {}).get("name")
                ]
                for df in csub_features:
                    dp = df["properties"]
                    dlevel = dp.get("level")
                    dname = str(dp["name"]).strip()
                    if dlevel not in ("district", None) or dname in PLACEHOLDER_ADMIN_NAMES:
                        continue
                    add_unique(
                        level3_rows,
                        _make_admin_record(
                            df,
                            3,
                            pname,
                            cname,
                            dname,
                            simplify_tol,
                            convert_gcj,
                        ),
                    )

    # Order level 3 -> level 2 -> level 1 so natural rowid tie-breaking prefers finest level.
    rows = level3_rows + level2_rows + level1_rows
    print(
        f"[China] Built admin_regions: total={len(rows)} "
        f"(level3={len(level3_rows)}, level2={len(level2_rows)}, level1={len(level1_rows)})"
    )
    return rows


def load_country_names(cache_dir: Path) -> dict[str, str]:
    info_path = cache_dir / "countryInfo.txt"
    raw = fetch_url_cached(COUNTRY_INFO_URL, info_path)
    if raw is None:
        raise RuntimeError("Failed fetching countryInfo.txt")
    mapping: dict[str, str] = {}
    for line in raw.decode("utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) >= 5 and cols[0] and cols[4]:
            mapping[cols[0]] = cols[4]
    return mapping


def _extract_city_aliases(name: str, ascii_name: str, alt_names_csv: str) -> str:
    aliases: list[str] = []
    seen: set[str] = {name}
    if ascii_name and ascii_name not in seen:
        seen.add(ascii_name)
        aliases.append(ascii_name)
    han_count = 0
    for token in alt_names_csv.split(","):
        t = token.strip()
        if not t or t in seen:
            continue
        if HAN_ALIAS_RE.match(t):
            seen.add(t)
            aliases.append(t)
            han_count += 1
            if han_count >= 16:
                break
    for extra in EXTRA_ZH_ALIASES.get(name, ()):
        if extra not in seen:
            seen.add(extra)
            aliases.append(extra)
    return " ".join(aliases)


def build_global_places(cache_dir: Path) -> list[tuple]:
    print("[Global] Fetching GeoNames countryInfo.txt & cities15000.zip...")
    country_names = load_country_names(cache_dir)
    zip_path = cache_dir / "cities15000.zip"
    if not zip_path.exists():
        fetch_url_cached(CITIES15000_URL, zip_path)

    candidates: list[dict] = []
    with zipfile.ZipFile(zip_path) as zf:
        with zf.open("cities15000.txt") as handle:
            for raw_line in handle:
                cols = raw_line.decode("utf-8").rstrip("\n").split("\t")
                if len(cols) < 15:
                    continue
                cc = cols[8].strip()
                fcode = cols[7].strip()
                if cc in EXCLUDED_GLOBAL_COUNTRIES or fcode in EXCLUDED_GEONAMES_FCODES:
                    continue
                name = cols[1].strip()
                if not name:
                    continue
                country = country_names.get(cc, cc)
                lat = float(cols[4])
                lon = float(cols[5])
                if not (-90.0 <= lat <= 90.0 and -180.0 <= lon <= 180.0):
                    continue
                pop = int(cols[14] or 0)
                aliases = _extract_city_aliases(name, cols[2].strip(), cols[3])
                candidates.append(
                    {
                        "name": name,
                        "country": country,
                        "display_name": f"{name}, {country}",
                        "aliases": aliases,
                        "lat": lat,
                        "lon": lon,
                        "cc": cc,
                        "fcode": fcode,
                        "pop": pop,
                    }
                )

    # Collapse minor wards/suburbs right on top of major metropolises so city-center
    # lookups resolve to "Tokyo, Japan" / "Paris, France" rather than inner wards.
    candidates.sort(key=lambda r: (-r["pop"], r["fcode"] != "PPLC"))
    kept: list[dict] = []
    buckets: dict[tuple[int, int], list[dict]] = {}
    for row in candidates:
        bx = int(math.floor(row["lon"] * 4.0))
        by = int(math.floor(row["lat"] * 4.0))
        cos_lat = max(math.cos(math.radians(row["lat"])), 0.1)
        absorbed = False
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                for major in buckets.get((bx + dx, by + dy), ()):
                    if (
                        major["cc"] == row["cc"]
                        and (major["pop"] >= 500_000 or major["fcode"] == "PPLC")
                        and row["pop"] < major["pop"] * 0.15
                    ):
                        dist = math.hypot(
                            (row["lon"] - major["lon"]) * cos_lat,
                            row["lat"] - major["lat"],
                        )
                        radius = 0.15 if major["pop"] >= 3_000_000 else 0.08
                        if dist <= radius:
                            absorbed = True
                            break
                if absorbed:
                    break
            if absorbed:
                break
        if not absorbed:
            kept.append(row)
            buckets.setdefault((bx, by), []).append(row)

    rows = [
        (
            r["name"],
            r["country"],
            r["display_name"],
            r["aliases"],
            r["lat"],
            r["lon"],
        )
        for r in kept
    ]
    print(
        f"[Global] Built global_places: {len(rows)} rows "
        f"(filtered from {len(candidates)} non-China candidates)"
    )
    return rows


def write_sqlite_db(
    output_path: Path,
    admin_rows: list[tuple],
    global_rows: list[tuple],
) -> None:
    output_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = output_path.with_suffix(".db.tmp")
    if tmp_path.exists():
        tmp_path.unlink()

    conn = sqlite3.connect(str(tmp_path))
    try:
        conn.execute("PRAGMA journal_mode = OFF;")
        conn.execute("PRAGMA synchronous = OFF;")
        conn.execute("PRAGMA temp_store = MEMORY;")

        conn.executescript(
            """
            CREATE TABLE admin_regions (
                id INTEGER PRIMARY KEY,
                adcode TEXT NOT NULL,
                level INTEGER NOT NULL,
                province TEXT NOT NULL,
                city TEXT NOT NULL,
                district TEXT NOT NULL,
                display_name TEXT NOT NULL,
                min_lon REAL NOT NULL,
                max_lon REAL NOT NULL,
                min_lat REAL NOT NULL,
                max_lat REAL NOT NULL,
                center_lon REAL NOT NULL,
                center_lat REAL NOT NULL,
                area_deg2 REAL NOT NULL,
                polygons BLOB NOT NULL
            );
            CREATE VIRTUAL TABLE admin_rtree USING rtree(
                id, min_lon, max_lon, min_lat, max_lat
            );
            CREATE TABLE global_places (
                id INTEGER PRIMARY KEY,
                name TEXT NOT NULL,
                country TEXT NOT NULL,
                display_name TEXT NOT NULL,
                aliases TEXT NOT NULL DEFAULT '',
                lat REAL NOT NULL,
                lon REAL NOT NULL
            );
            CREATE VIRTUAL TABLE global_rtree USING rtree(
                id, min_lon, max_lon, min_lat, max_lat
            );
            """
        )

        cur = conn.cursor()
        for row_id, rec in enumerate(admin_rows, start=1):
            cur.execute(
                """
                INSERT INTO admin_regions (
                    id, adcode, level, province, city, district, display_name,
                    min_lon, max_lon, min_lat, max_lat,
                    center_lon, center_lat, area_deg2, polygons
                ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (row_id, *rec),
            )
            cur.execute(
                "INSERT INTO admin_rtree (id, min_lon, max_lon, min_lat, max_lat) VALUES (?, ?, ?, ?, ?)",
                (row_id, rec[6], rec[7], rec[8], rec[9]),
            )

        for row_id, rec in enumerate(global_rows, start=1):
            cur.execute(
                """
                INSERT INTO global_places (id, name, country, display_name, aliases, lat, lon)
                VALUES (?, ?, ?, ?, ?, ?, ?)
                """,
                (row_id, *rec),
            )
            lat, lon = rec[4], rec[5]
            cur.execute(
                "INSERT INTO global_rtree (id, min_lon, max_lon, min_lat, max_lat) VALUES (?, ?, ?, ?, ?)",
                (row_id, lon, lon, lat, lat),
            )

        conn.commit()
        conn.execute("ANALYZE;")
        conn.execute("PRAGMA journal_mode = DELETE;")
        conn.execute("VACUUM;")
    finally:
        conn.close()

    os.replace(tmp_path, output_path)
    size_mb = output_path.stat().st_size / (1024.0 * 1024.0)
    print(f"[DB] Wrote {output_path} ({size_mb:.2f} MB)")


def _min_dist_sq_to_polygons(
    lon: float,
    lat: float,
    cos_lat: float,
    polys: list[list[list[tuple[float, float]]]],
) -> float:
    best = float("inf")
    for rings in polys:
        for ring in rings:
            for i in range(len(ring) - 1):
                ax, ay = ring[i]
                bx, by = ring[i + 1]
                d2 = point_segment_dist_sq(
                    lon * cos_lat,
                    lat,
                    ax * cos_lat,
                    ay,
                    bx * cos_lat,
                    by,
                )
                if d2 < best:
                    best = d2
    return best


def reverse_geocode_python(conn: sqlite3.Connection, lat: float, lon: float) -> str | None:
    if not (math.isfinite(lat) and math.isfinite(lon)):
        return None
    if not (-90.0 <= lat <= 90.0 and -180.0 <= lon <= 180.0):
        return None
    if abs(lat) <= 1e-6 and abs(lon) <= 1e-6:
        return None

    rows = conn.execute(
        """
        SELECT r.display_name, r.polygons
        FROM admin_rtree rt
        JOIN admin_regions r ON r.id = rt.id
        WHERE rt.min_lon <= ? AND rt.max_lon >= ?
          AND rt.min_lat <= ? AND rt.max_lat >= ?
        ORDER BY r.level DESC, r.area_deg2 ASC
        """,
        (lon, lon, lat, lat),
    ).fetchall()
    for display_name, blob in rows:
        if point_in_polygons(lon, lat, unpack_polygons_blob(blob)):
            return str(display_name)

    cos_lat = max(math.cos(math.radians(lat)), 0.1)
    if CHINA_BOX[0] <= lat <= CHINA_BOX[1] and CHINA_BOX[2] <= lon <= CHINA_BOX[3]:
        win = 0.5
        win_lon = win / cos_lat
        coastal_rows = conn.execute(
            """
            SELECT r.display_name, r.level, r.area_deg2, r.polygons
            FROM admin_rtree rt
            JOIN admin_regions r ON r.id = rt.id
            WHERE rt.max_lon >= ? AND rt.min_lon <= ?
              AND rt.max_lat >= ? AND rt.min_lat <= ?
            """,
            (lon - win_lon, lon + win_lon, lat - win, lat + win),
        ).fetchall()
        best_hit: tuple[float, int, float, str] | None = None
        for display_name, level, area_deg2, blob in coastal_rows:
            d2 = _min_dist_sq_to_polygons(lon, lat, cos_lat, unpack_polygons_blob(blob))
            if d2 <= 0.25:
                key = (d2, -int(level), float(area_deg2), str(display_name))
                if best_hit is None or key < best_hit:
                    best_hit = key
        if best_hit is not None:
            return best_hit[3]

    for win, max_d2 in ((0.5, 0.25), (2.5, 4.0), (10.0, 4.0)):
        win_lon = win / cos_lat
        places = conn.execute(
            """
            SELECT p.display_name, p.lat, p.lon
            FROM global_rtree rt
            JOIN global_places p ON p.id = rt.id
            WHERE rt.max_lon >= ? AND rt.min_lon <= ?
              AND rt.max_lat >= ? AND rt.min_lat <= ?
            """,
            (lon - win_lon, lon + win_lon, lat - win, lat + win),
        ).fetchall()
        if not places:
            continue
        best_place: tuple[float, str] | None = None
        for display_name, plat, plon in places:
            d2 = ((plon - lon) * cos_lat) ** 2 + (plat - lat) ** 2
            if d2 <= max_d2 and (best_place is None or d2 < best_place[0]):
                best_place = (d2, str(display_name))
        if best_place is not None:
            return best_place[1]
    return None


def _exact_pip_python(conn: sqlite3.Connection, lat: float, lon: float) -> str | None:
    rows = conn.execute(
        """
        SELECT r.display_name, r.polygons
        FROM admin_rtree rt
        JOIN admin_regions r ON r.id = rt.id
        WHERE rt.min_lon <= ? AND rt.max_lon >= ?
          AND rt.min_lat <= ? AND rt.max_lat >= ?
        ORDER BY r.level DESC, r.area_deg2 ASC
        """,
        (lon, lon, lat, lat),
    ).fetchall()
    for display_name, blob in rows:
        if point_in_polygons(lon, lat, unpack_polygons_blob(blob)):
            return str(display_name)
    return None


def verify_database(db_path: Path) -> None:
    if not db_path.exists():
        raise AssertionError(f"Database not found: {db_path}")

    conn = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True)
    try:
        admin_count = conn.execute("SELECT COUNT(*) FROM admin_regions").fetchone()[0]
        admin_rt_count = conn.execute("SELECT COUNT(*) FROM admin_rtree").fetchone()[0]
        global_count = conn.execute("SELECT COUNT(*) FROM global_places").fetchone()[0]
        global_rt_count = conn.execute("SELECT COUNT(*) FROM global_rtree").fetchone()[0]
        assert admin_count >= 2800, f"Too few admin_regions: {admin_count}"
        assert admin_count == admin_rt_count, "admin_regions vs admin_rtree mismatch"
        assert global_count >= 25000, f"Too few global_places: {global_count}"
        assert global_count == global_rt_count, "global_places vs global_rtree mismatch"

        rtree_bad = conn.execute(
            """
            SELECT COUNT(*) FROM admin_regions r
            JOIN admin_rtree rt ON rt.id = r.id
            WHERE rt.min_lon > r.min_lon + 1e-7 OR rt.max_lon < r.max_lon - 1e-7
               OR rt.min_lat > r.min_lat + 1e-7 OR rt.max_lat < r.max_lat - 1e-7
            """
        ).fetchone()[0]
        assert rtree_bad == 0, f"R-Tree bbox fails to enclose {rtree_bad} rows"

        bad_names = conn.execute(
            """
            SELECT COUNT(*) FROM admin_regions
            WHERE display_name = ''
               OR display_name LIKE '%市辖区%'
               OR display_name LIKE '%直辖县级%'
               OR district IN ('市辖区', '县')
               OR city IN ('市辖区', '县')
               OR display_name LIKE '%省 %'
               OR (city LIKE '%市' AND city != '吉林市')
            """
        ).fetchone()[0]
        assert bad_names == 0, f"Found {bad_names} unnormalized/placeholder display_name rows"

        alias_count = conn.execute(
            "SELECT COUNT(*) FROM global_places WHERE aliases != ''"
        ).fetchone()[0]
        assert alias_count >= 5000, f"Too few global_places aliases: {alias_count}"

        # Verify every serialized polygon BLOB parses cleanly & has positive-area closed rings
        # fully inside the stored bbox.
        for adcode, minx, maxx, miny, maxy, blob in conn.execute(
            "SELECT adcode, min_lon, max_lon, min_lat, max_lat, polygons FROM admin_regions"
        ):
            polys = unpack_polygons_blob(blob)
            assert polys, f"Empty polygon list for {adcode}"
            for rings in polys:
                for ring in rings:
                    assert ring_abs_area(ring) > 0.0, f"Zero-area ring in {adcode}"
                    for px, py in ring:
                        assert (
                            minx - 1e-7 <= px <= maxx + 1e-7 and miny - 1e-7 <= py <= maxy + 1e-7
                        ), f"Ring vertex out of bbox in {adcode}"

        # Exact Point-in-Polygon checks (must resolve without coastal fallback).
        exact_checks = [
            ("Shenzhen Dapeng Xichong", 22.4820, 114.5520, "广东 深圳 龙岗区"),
            ("Beijing Tiananmen", 39.9073, 116.3913, "北京 东城区"),
            ("Dongguan", 23.0207, 113.7518, "广东 东莞"),
            ("Hong Kong Central", 22.2819, 114.1580, "香港 中西区"),
            ("Macau Ruins of St Paul", 22.1976, 113.5409, "澳门 花王堂区"),
            ("Hebei Sanhe Enclave", 39.9830, 116.8090, "河北 廊坊 三河市"),
            ("Jilin City", 43.8380, 126.5500, "吉林 吉林市 船营区"),
            ("Hainan Lingshui", 18.5060, 110.0370, "海南 陵水黎族自治县"),
            ("Hainan Danzhou", 19.5210, 109.5810, "海南 儋州"),
            ("Jiayuguan", 39.7730, 98.2890, "甘肃 嘉峪关"),
            ("Taipei", 25.0330, 121.5654, "台湾"),
        ]
        for label, lat, lon, expected in exact_checks:
            res = _exact_pip_python(conn, lat, lon)
            assert res == expected, f"Exact PIP {label} ({lat}, {lon}) -> '{res}', expected '{expected}'"
            print(f"  [Verify PIP OK] {label} ({lat}, {lon}) -> {res}")

        # Full resolver anchor checks (including coastal/global places).
        checks = [
            ("Shenzhen Dameisha", 22.6077, 114.3227, ("广东", "深圳")),
            ("Huizhou Huidong", 22.7850, 114.7290, ("广东", "惠州", "惠东县")),
            ("Beihai Weizhou Island", 21.0522, 109.1389, ("广西", "北海", "海城区")),
            ("Xiangtan", 27.8890, 112.8610, ("湖南", "湘潭")),
            ("Chenzhou", 25.8090, 113.0320, ("湖南", "郴州")),
            ("Turpan", 42.7860, 88.6429, ("新疆", "吐鲁番")),
            ("Zhangjiajie", 29.3672, 110.6150, ("湖南", "张家界")),
            ("Tokyo", 35.6762, 139.6503, ("Tokyo, Japan",)),
            ("London", 51.5074, -0.1278, ("London, United Kingdom",)),
        ]
        for label, lat, lon, required_tokens in checks:
            res = reverse_geocode_python(conn, lat, lon)
            assert res is not None, f"{label} ({lat}, {lon}) returned None"
            for tok in required_tokens:
                assert tok in res, f"{label} ({lat}, {lon}) -> '{res}' missing '{tok}'"
            assert "北京 北京" not in res, f"Duplicate municipality in '{res}'"
            print(f"  [Verify OK] {label} ({lat}, {lon}) -> {res}")

        ocean = reverse_geocode_python(conn, 0.0, -160.0)
        assert ocean is None, f"Open ocean should return None, got '{ocean}'"
        zero = reverse_geocode_python(conn, 0.0, 0.0)
        assert zero is None, f"(0, 0) should return None, got '{zero}'"
        print("  [Verify OK] Open ocean & (0,0) -> None")

        size_mb = db_path.stat().st_size / (1024.0 * 1024.0)
        assert size_mb < 25.0, f"DB size {size_mb:.2f} MB exceeds 25 MB limit"
        print(
            f"SELF_CHECK_OK admin_regions={admin_count} global_places={global_count} "
            f"aliases={alias_count} size_mb={size_mb:.2f}"
        )
    finally:
        conn.close()


def parse_args(argv: list[str]) -> argparse.Namespace:
    default_out = Path(__file__).resolve().parent.parent / "MImageNew" / "Map" / "geocoder.db"
    default_cache = Path(tempfile.gettempdir()) / "mimage-geobuild-cache"
    parser = argparse.ArgumentParser(description="Build offline WGS-84 geocoder.db")
    parser.add_argument("--output", type=Path, default=default_out, help="Output SQLite DB path")
    parser.add_argument("--cache-dir", type=Path, default=default_cache, help="Download cache directory")
    parser.add_argument("--simplify-tol", type=float, default=0.002, help="Douglas-Peucker tolerance in degrees")
    parser.add_argument("--workers", type=int, default=8, help="Concurrent DataV fetch workers")
    parser.add_argument("--verify", action="store_true", help="Run PIP + R-Tree self-check after build")
    parser.add_argument("--verify-only", action="store_true", help="Only run self-check on existing output DB")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    args = parse_args(argv if argv is not None else sys.argv[1:])

    if not args.verify_only:
        args.cache_dir.mkdir(parents=True, exist_ok=True)
        print(f"[Build] Cache dir: {args.cache_dir}")
        admin_rows = build_admin_regions(
            args.cache_dir,
            simplify_tol=args.simplify_tol,
            max_workers=args.workers,
        )
        global_rows = build_global_places(args.cache_dir)
        write_sqlite_db(args.output, admin_rows, global_rows)

    if args.verify or args.verify_only:
        print(f"[Verify] Running R-Tree + PIP self-check on {args.output}...")
        verify_database(args.output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
