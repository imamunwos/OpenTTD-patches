#!/usr/bin/env python3
"""「実際の地図から作る」で使う同梱データ(bin/geodata/)を作る。

入力(すべて利用者が用意する。出典と利用条件は bin/geodata/README.md を参照):
  --regions     市区町村の名前と位置。npm の @kurashina-design/machi-regions の dist/data/regions.json
  --polygons    市区町村の境界。npm の japan-choropleth の data/geojson/municipalities.geojson
  --cities      世界の都市。GeoNames の cities1000.txt
  --tiles       ズーム10の標高タイル(terrarium 形式)を 10_x_y.png の名前で置いたフォルダ
  --population  市区町村別の人口。「コード,人口」の CSV(省略すると GeoNames の人口を使う)
"""

import argparse
import collections
import csv
import json
import math
import os
import struct

ZOOM = 10
TILE = 256
MIN_WORLD_POPULATION = 10000

REGIONS = [
    ('北海道', '01-01'), ('東北', '02-07'), ('関東', '08-14'), ('中部', '15-23'),
    ('近畿', '24-30'), ('中国', '31-35'), ('四国', '36-39'), ('九州', '40-46'), ('沖縄', '47-47'),
]


def project(lat, lon, zoom=ZOOM):
    size = TILE * 2 ** zoom
    return (lon + 180) / 360 * size, (1 - math.asinh(math.tan(math.radians(lat))) / math.pi) / 2 * size


def distance_km(lat1, lon1, lat2, lon2):
    return math.hypot((lat1 - lat2) * 111.2, (lon1 - lon2) * 111.2 * math.cos(math.radians(lat1)))


def read_geonames(path):
    with open(path, encoding='utf-8', newline='') as f:
        return [r for r in csv.reader(f, delimiter='\t', quoting=csv.QUOTE_NONE) if len(r) >= 15]


def short_name(m):
    return m['ward'] or m['name'].removeprefix(m['county'] or '')


def geonames_population(m, rows):
    """同じ名前が25km以内にある GeoNames の項目の人口。見つからなければ 0。"""
    name = short_name(m)
    best = 0
    for r in rows:
        lat, lon = float(r[4]), float(r[5])
        if abs(lat - m['latitude']) > 0.25 or distance_km(m['latitude'], m['longitude'], lat, lon) > 25:
            continue
        names = r[3].split(',')
        if name in names or name[:-1] in names:
            best = max(best, int(r[14]))
    return best


def make_japan(args, out):
    with open(args.regions, encoding='utf-8') as f:
        data = json.load(f)
    population = {}
    if args.population:
        with open(args.population, encoding='utf-8', newline='') as f:
            population = {r[0]: int(r[1]) for r in csv.reader(f) if r and r[0].isdigit()}
        # 2014年より後に市になり、コードが変わった所(富谷市、那珂川市)
        for new, old in (('04216', '04423'), ('40231', '40305')):
            population.setdefault(new, population.get(old, 0))
    rows = [r for r in read_geonames(args.cities) if r[8] == 'JP']

    # 政令指定都市の区は人口の表にないので、市の人口を区の数で割る。区のコードは市のコードの後に続く。
    cities = sorted(m['code'] for m in data['municipalities'] if m['municipalityType'] == 'designated_city')
    wards = collections.defaultdict(list)
    for m in data['municipalities']:
        if m['municipalityType'] == 'designated_city_ward':
            wards[max(c for c in cities if c < m['code'])].append(m['code'])
    for city, codes in wards.items():
        for code in codes:
            population.setdefault(code, population.get(city, 0) // len(codes))

    towns = []
    missing = []
    for m in data['municipalities']:
        if m['latitude'] is None:
            continue
        kind = m['municipalityType']
        pop = population.get(m['code'], 0) if args.population else geonames_population(m, rows)
        if pop == 0:
            missing.append(m['name'])
            # 避難や新設で人口の記録がない所も、小さな町として残す。
            pop = {'village': 2500, 'town': 9000}.get(kind, 30000)
        # 0: いつも使う、1: 区に分けないときだけ使う、2: 区に分けるときだけ使う
        level = {'designated_city': 1, 'designated_city_ward': 2, 'special_ward': 2}.get(kind, 0)
        towns.append([m['code'], level, short_name(m), m['latitude'], m['longitude'], pop])
    tokyo = [t for t in towns if t[0].startswith('131') and t[1] == 2]
    towns.append(['13100', 1, '東京', 35.6812, 139.7671, sum(t[5] for t in tokyo)])
    towns.sort(key=lambda t: t[0])

    with open(os.path.join(out, 'japan_towns.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('# level\tname\tprefecture\tlatitude\tlongitude\tpopulation\n')
        for code, level, name, lat, lon, pop in towns:
            pref = data['prefectures'][int(code[:2]) - 1]['name']
            f.write(f'{level}\t{name}\t{pref}\t{lat:.4f}\t{lon:.4f}\t{pop}\n')
    print(f'日本の町: {len(towns)} 件、人口なし {len(missing)} 件 {missing[:20]}')

    def bounds(codes):
        # 遠くの島は、本土を見やすくするために範囲から外す(東京の島、鹿児島の屋久島より南、沖縄の先島)。
        pts = [t for t in towns if t[0][:2] in codes and not '13360' <= t[0] <= '13499' and
               not (t[0][:2] == '46' and t[3] < 30.9) and not (t[0][:2] == '47' and (t[4] < 127 or t[4] > 129))]
        xy = [project(t[3], t[4]) for t in pts]
        xs, ys = sorted(p[0] for p in xy), sorted(p[1] for p in xy)
        cut = len(xs) // 33
        xs, ys = xs[cut:len(xs) - cut], ys[cut:len(ys) - cut]
        x, y = (xs[0] + xs[-1]) / 2, (ys[0] + ys[-1]) / 2
        size = TILE * 2 ** ZOOM
        lat = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * y / size))))
        km = max(xs[-1] - xs[0], ys[-1] - ys[0]) / size * 40075 * math.cos(math.radians(lat))
        return lat, x / size * 360 - 180, max(40, math.ceil(km * 1.25 / 10) * 10)

    with open(os.path.join(out, 'places.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('# level\tname\tlatitude\tlongitude\twidth in km\n')
        f.write('0\t日本全体\t37.5000\t137.0000\t2000\n')
        for name, span in REGIONS:
            first, last = (int(s) for s in span.split('-'))
            codes = [f'{c:02}' for c in range(first, last + 1)]
            lat, lon, km = bounds(codes)
            if first != last:
                f.write(f'0\t{name}\t{lat:.4f}\t{lon:.4f}\t{km}\n')
            for c in codes:
                lat, lon, km = bounds([c])
                f.write(f'{0 if first == last else 1}\t{data["prefectures"][int(c) - 1]["name"]}\t{lat:.4f}\t{lon:.4f}\t{km}\n')


def is_katakana(s):
    return all('\u30a0' <= c <= '\u30ff' or c in '・=＝' for c in s)


def make_world(args, out):
    count = collections.Counter()
    with open(os.path.join(out, 'world_towns.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('# name\tlatitude\tlongitude\tpopulation\n')
        for r in read_geonames(args.cities):
            if r[8] == 'JP' or int(r[14]) < MIN_WORLD_POPULATION or r[7] in ('PPLX', 'PPLH', 'PPLQ', 'PPLW'):
                continue
            kana = [a for a in r[3].split(',') if len(a) > 1 and is_katakana(a)]
            name = min(kana, key=len) if kana else (r[2] or r[1])
            count[bool(kana)] += 1
            f.write(f'{name}\t{float(r[4]):.3f}\t{float(r[5]):.3f}\t{r[14]}\n')
    print(f'世界の町: カタカナ {count[True]} 件、英字 {count[False]} 件')


def make_lowland(args, out):
    """海面より低い陸地(標高だけでは海と区別できない所)を、ズーム10の画素の並びで書き出す。"""
    import numpy as np
    from PIL import Image, ImageDraw

    cache = {}

    def tile(tx, ty):
        if (tx, ty) not in cache:
            path = os.path.join(args.tiles, f'{ZOOM}_{tx}_{ty}.png')
            if os.path.exists(path):
                a = np.asarray(Image.open(path).convert('RGB')).astype(np.float32)
                cache[tx, ty] = a[..., 0] * 256 + a[..., 1] + a[..., 2] / 256 - 32768
            else:
                cache[tx, ty] = np.zeros((TILE, TILE), np.float32)
        return cache[tx, ty]

    with open(args.polygons, encoding='utf-8') as f:
        features = json.load(f)['features']
    low = collections.defaultdict(set)
    for feature in features:
        geometry = feature['geometry']
        polygons = [geometry['coordinates']] if geometry['type'] == 'Polygon' else geometry['coordinates']
        for polygon in polygons:
            rings = [[project(lat, lon) for lon, lat in ring] for ring in polygon]
            x0, y0 = (math.floor(min(p[i] for p in rings[0])) for i in (0, 1))
            x1, y1 = (math.ceil(max(p[i] for p in rings[0])) for i in (0, 1))
            if x1 - x0 < 3 or y1 - y0 < 3:
                continue
            mask = Image.new('1', (x1 - x0 + 1, y1 - y0 + 1))
            draw = ImageDraw.Draw(mask)
            for i, ring in enumerate(rings):
                draw.polygon([(x - x0, y - y0) for x, y in ring], fill=0 if i else 1)
            mask = np.asarray(mask)
            for ty in range(y0 // TILE, y1 // TILE + 1):
                for tx in range(x0 // TILE, x1 // TILE + 1):
                    ax, ay = max(x0, tx * TILE), max(y0, ty * TILE)
                    bx, by = min(x1 + 1, tx * TILE + TILE), min(y1 + 1, ty * TILE + TILE)
                    h = tile(tx, ty)[ay - ty * TILE:by - ty * TILE, ax - tx * TILE:bx - tx * TILE]
                    hit = mask[ay - y0:by - y0, ax - x0:bx - x0] & (h <= -0.5) & (h >= -12)
                    for y, x in zip(*np.nonzero(hit)):
                        low[int(y) + ay].add(int(x) + ax)
    runs = []
    for y in sorted(low):
        start = last = None
        for x in sorted(low[y]):
            if start is not None and x == last + 1 and x - start < 65535:
                last = x
                continue
            if start is not None:
                runs.append((y, start, last - start + 1))
            start = last = x
        runs.append((y, start, last - start + 1))
    with open(os.path.join(out, 'japan_lowland.dat'), 'wb') as f:
        for run in runs:
            f.write(struct.pack('<IIH', *run))
    print(f'海面より低い陸地: {sum(r[2] for r in runs)} 画素、{len(runs)} 区間')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ('regions', 'polygons', 'cities', 'tiles'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--population')
    parser.add_argument('--out', default=os.path.join(os.path.dirname(__file__), '..', '..', 'bin', 'geodata'))
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    make_japan(args, args.out)
    make_world(args, args.out)
    make_lowland(args, args.out)


if __name__ == '__main__':
    main()
