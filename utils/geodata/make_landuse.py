#!/usr/bin/env python3
"""bin/geodata/landuse.dat を、ESA WorldCover 2021 v200(Amazon S3 の公開データ)から作る。

使い方: make_landuse.py --polygons municipalities.geojson --cache 作業用のフォルダ --out 出力先のフォルダ
--polygons は make_geodata.py と同じ、日本の市区町村の境界。rasterio、numpy、shapely が必要。

画素は Web メルカトル図法で、日本は 2^-18(約120m)、世界は 2^-15(約1.2km)。画素ごとに、
いちばん多い区分(0: そのほか、1: 森、2: 農地、3: 市街地)を選ぶ。256×256画素のブロックごとに、
次の形で並べる。区分が1種類もない(すべて0の)ブロックは省く。

    ズーム(1バイト) x(2バイト) y(2バイト) 長さ(4バイト) PNG(8ビットのグレースケール、値は区分)
"""

import argparse
import json
import math
import pathlib
import re
import struct
import urllib.parse
import urllib.request
import zlib
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor

import numpy as np

BUCKET = 'https://esa-worldcover.s3.eu-central-1.amazonaws.com/'
BLOCK = 256
# 名前: (ズーム, 元の1ファイルから読み出す大きさ, 1画素の標本の数の平方根)
LEVELS = {'world': (15, 1125, 3), 'japan': (18, 9000, 4)}
CLASSES = np.zeros(256, np.uint8)
CLASSES[[20, 30, 60, 70, 90, 100]] = 4  # そのほかの陸地
CLASSES[[10, 95]] = 1
CLASSES[40] = 2
CLASSES[50] = 3


def list_files():
    names, token = [], ''
    while True:
        more = '&continuation-token=' + urllib.parse.quote(token, safe='') if token else ''
        text = urllib.request.urlopen(BUCKET + '?list-type=2&prefix=v200/2021/map/' + more).read().decode()
        names += re.findall(r'<Key>([^<]*_Map\.tif)</Key>', text)
        match = re.search(r'<NextContinuationToken>([^<]*)<', text)
        if not match:
            return names
        token = match[1]


def position(name):
    """ファイル名から、南西の角の緯度と経度を得る。"""
    ns, lat, ew, lon = re.search(r'_([NS])(\d+)([EW])(\d+)_', name).groups()
    return int(lat) * (1 if ns == 'N' else -1), int(lon) * (1 if ew == 'E' else -1)


def download(name, size, path):
    import rasterio
    if path.exists():
        return
    for attempt in range(4):
        try:
            with rasterio.Env(GDAL_DISABLE_READDIR_ON_OPEN='EMPTY_DIR'), rasterio.open(BUCKET + name) as data:
                np.save(path, data.read(1, out_shape=(size, size)))
            return
        except rasterio.errors.RasterioIOError as e:
            error = e
    raise error


def mercator(lat):
    return 0.5 - math.log(math.tan(math.pi / 4 + math.radians(lat) / 2)) / (2 * math.pi)


def classify(args):
    """1ファイル分の画素の区分。(最初の行, 最初の列, 区分)を返す。"""
    path, lat, lon, zoom, samples = args
    data = CLASSES[np.load(path)]
    size = data.shape[0]
    n = 1 << zoom
    x0, x1 = (round((v + 180) / 360 * n) for v in (lon, lon + 3))
    y0, y1 = (round(mercator(min(max(v, -85), 85)) * n) for v in (lat + 3, lat))
    if y1 <= y0:
        return None
    offsets = (np.arange(samples) + 0.5) / samples
    xs = ((x0 + np.arange(x1 - x0)[:, None] + offsets) / n * 360 - 180 - lon).ravel() / 3 * size
    lats = np.degrees(np.arctan(np.sinh(np.pi * (1 - 2 * (y0 + np.arange(y1 - y0)[:, None] + offsets) / n)))).ravel()
    ys = (lat + 3 - lats) / 3 * size
    picked = data[np.clip(ys.astype(int), 0, size - 1)][:, np.clip(xs.astype(int), 0, size - 1)]
    counts = np.stack([
        (picked == c).reshape(y1 - y0, samples, x1 - x0, samples).sum((1, 3), dtype=np.uint8) for c in (4, 1, 2, 3)])
    return y0, x0, counts.argmax(0).astype(np.uint8)


def smooth(grid):
    """周りの8画素のうち7画素以上が同じ別の区分なら、それに合わせる。"""
    padded = np.pad(grid, 1, mode='edge')
    around = [padded[1 + dy:padded.shape[0] - 1 + dy, 1 + dx:padded.shape[1] - 1 + dx]
              for dy in (-1, 0, 1) for dx in (-1, 0, 1) if dy or dx]
    result = grid.copy()
    for c in range(4):
        result[sum((a == c).astype(np.uint8) for a in around) >= 7] = c
    return result


def png(block):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    # 1画素2ビットに詰める。値は 0, 85, 170, 255 として読まれる。
    packed = block[:, 0::4] << 6 | block[:, 1::4] << 4 | block[:, 2::4] << 2 | block[:, 3::4]
    lines = np.concatenate([np.zeros((BLOCK, 1), np.uint8), packed], 1).tobytes()
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', BLOCK, BLOCK, 2, 0, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(lines, 9)) + chunk(b'IEND', b''))


def write_level(out, zoom, parts, wanted):
    n = 1 << zoom
    parts = [p for p in parts if p]
    top = min(p[0] for p in parts) // BLOCK * BLOCK
    left = min(p[1] for p in parts) // BLOCK * BLOCK
    bottom = -(-max(p[0] + p[2].shape[0] for p in parts) // BLOCK) * BLOCK
    right = -(-max(p[1] + p[2].shape[1] for p in parts) // BLOCK) * BLOCK
    grid = np.zeros((bottom - top, right - left), np.uint8)
    for y, x, data in parts:
        grid[y - top:y - top + data.shape[0], x - left:x - left + data.shape[1]] = data
    count = size = 0
    for y in range(0, grid.shape[0], BLOCK):
        for x in range(0, grid.shape[1], BLOCK):
            block = smooth(grid[max(y - 1, 0):y + BLOCK + 1, max(x - 1, 0):x + BLOCK + 1])
            block = block[min(y, 1):, min(x, 1):][:BLOCK, :BLOCK]
            if not block.any() or not wanted((x + left) / n, (y + top) / n, BLOCK / n):
                continue
            data = png(block)
            out.write(struct.pack('<BHHI', zoom, (x + left) // BLOCK, (y + top) // BLOCK, len(data)) + data)
            count += 1
            size += len(data)
    print(f'ズーム {zoom}: {count} ブロック、{size / 1e6:.1f} MB', flush=True)


def main():
    from shapely.geometry import box, shape
    from shapely.strtree import STRtree

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--polygons', type=pathlib.Path, required=True)
    parser.add_argument('--cache', type=pathlib.Path, required=True)
    parser.add_argument('--out', type=pathlib.Path, required=True)
    args = parser.parse_args()

    japan = STRtree([shape(f['geometry']) for f in json.loads(args.polygons.read_text())['features']])

    def is_japan(x, y, size):
        lon0, lon1 = x * 360 - 180, (x + size) * 360 - 180
        lat1, lat0 = (math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * v)))) for v in (y, y + size))
        return len(japan.query(box(lon0, lat0, lon1, lat1), predicate='intersects')) > 0

    files = [(name, *position(name)) for name in list_files()]
    with open(args.out / 'landuse.dat', 'wb') as out:
        for level, (zoom, size, samples) in LEVELS.items():
            wanted = files if level == 'world' else [
                f for f in files if len(japan.query(box(f[2], f[1], f[2] + 3, f[1] + 3), predicate='intersects'))]
            folder = args.cache / level
            folder.mkdir(parents=True, exist_ok=True)
            jobs = [(folder / f'{lat}_{lon}.npy', lat, lon, zoom, samples) for _, lat, lon in wanted]
            with ThreadPoolExecutor(16 if level == 'world' else 6) as pool:
                list(pool.map(lambda a: download(a[0][0], size, a[1][0]), zip(wanted, jobs)))
            with ProcessPoolExecutor(4) as pool:
                parts = list(pool.map(classify, jobs, chunksize=4))
            write_level(out, zoom, parts, is_japan if level == 'japan' else lambda x, y, size: True)


if __name__ == '__main__':
    main()
