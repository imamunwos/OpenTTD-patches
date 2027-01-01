#!/usr/bin/env python3
"""「実際の地図から作る」で使う湖と川(bin/geodata/lakes.dat、rivers.dat)を作る。

入力(出典と利用条件は bin/geodata/README.md を参照):
  --world     Overture Maps の base/water から、名前のある川と、大きな湖を抜き出した parquet
  --japan     同じく、日本の周りの川、湖、貯水池をすべて抜き出した parquet
  --polygons  市区町村の境界(日本にあるかどうかの判定に使う)

どちらの parquet も、列は n(名前)、geometry(WKB)、subtype、class。

出力は、どちらも重要なものから順に、次の並びを繰り返す。数は可変長(7ビットずつ、下位から)。
  重要度(川は長さ km、湖は面積 0.01 km2)、点の数、点(前の点との差。ジグザグ符号)
位置は Web メルカトルの全体を 2^21 に分けた単位。川は上流から下流へ並ぶ。
"""

import argparse
import collections
import json
import math
import os

import duckdb
import numpy as np
import shapely

UNITS = 2 ** 21
JAPAN_RIVER_KM, WORLD_RIVER_KM = 5, 150
JAPAN_LAKE_KM2, WORLD_LAKE_KM2 = 0.1, 30
JAPAN_TOLERANCE, WORLD_TOLERANCE = 2, 25  # 単位は 2^-21(赤道で約19m)


def project(points):
    lon, lat = points[:, 0], np.clip(points[:, 1], -85, 85)
    return np.stack([(lon + 180) / 360 * UNITS, (1 - np.arcsinh(np.tan(np.radians(lat))) / math.pi) / 2 * UNITS], axis=1)


def length_km(points):
    lat = np.radians((points[1:, 1] + points[:-1, 1]) / 2)
    return float(np.hypot(np.diff(points[:, 0]) * np.cos(lat), np.diff(points[:, 1])).sum() * 111.2)


def longest_path(ways):
    """同じ名前でつながった線の中から、流れに沿っていちばん長い道を選ぶ。"""
    out = collections.defaultdict(list)
    for i, (start, _, _, _) in enumerate(ways):
        out[start].append(i)
    best = {}  # 節点 -> (そこから下流の長さ, 次の線)
    for root in list(out):
        stack = [(root, False)]
        active = set()
        while stack:
            node, done = stack.pop()
            if done:
                active.discard(node)
                best[node] = max(((ways[i][2] + best.get(ways[i][1], (0, None))[0], i) for i in out[node]), default=(0, None))
                continue
            if node in best or node in active:
                continue
            active.add(node)
            stack.append((node, True))
            for i in out.get(node, ()):
                if ways[i][1] not in best and ways[i][1] not in active and ways[i][1] in out:
                    stack.append((ways[i][1], False))
    start = max(out, key=lambda n: best[n][0])
    path, seen, node = [], set(), start
    while node in best and best[node][1] is not None and node not in seen:
        seen.add(node)
        path.append(best[node][1])
        node = ways[best[node][1]][1]
    return path


def components(ways):
    parent = {}

    def find(a):
        while parent.setdefault(a, a) != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a
    for start, end, _, _ in ways:
        parent[find(start)] = find(end)
    groups = collections.defaultdict(list)
    for w in ways:
        groups[find(w[0])].append(w)
    return groups.values()


def make_rivers(rows, minimum):
    """同じ名前の線をつなぎ、名前が変わる所もつないで、(長さ, 点) の一覧を返す。"""
    by_name = collections.defaultdict(list)
    for name, geometry in rows:
        points = shapely.get_coordinates(geometry)
        by_name[name].append((tuple(points[0]), tuple(points[-1]), length_km(points), points))
    rivers = []
    for ways in by_name.values():
        for group in components(ways):
            path = longest_path(group)
            points = np.concatenate([group[i][3] if k == 0 else group[i][3][1:] for k, i in enumerate(path)])
            rivers.append([sum(group[i][2] for i in path), points])
    rivers.sort(key=lambda r: -r[0])

    # 川が別の川の始点で終わるなら、名前が変わっただけの1本の川。いちばん長いものをつなぐ。
    by_start = {}
    for i, (_, points) in enumerate(rivers):
        by_start.setdefault(tuple(points[0]), i)
    gone = {}
    for i, river in enumerate(rivers):
        while i not in gone:
            j = by_start.get(tuple(river[1][-1]))
            if j is None or j == i or j in gone:
                break
            gone[j] = i
            river[0] += rivers[j][0]
            river[1] = np.concatenate([river[1], rivers[j][1][1:]])
    rivers = [r for i, r in enumerate(rivers) if i not in gone]

    # 長い支流が流れ込む川は、支流と同じだけ重要とする。下流の川が先に並ぶ。
    rivers.sort(key=lambda r: -r[0])
    rivers = [r for r in rivers if r[0] >= minimum / 4]
    at = {}
    for i, (_, points) in enumerate(rivers):
        for p in map(tuple, points[:-1]):
            at.setdefault(p, i)
    into = [at.get(tuple(points[-1])) for _, points in rivers]
    depth = [0] * len(rivers)
    for i in range(len(rivers)):
        j, seen = into[i], {i}
        while j is not None and j not in seen:
            seen.add(j)
            depth[i] += 1
            rivers[j][0] = max(rivers[j][0], rivers[i][0])
            j = into[j]
    order = sorted(range(len(rivers)), key=lambda i: (-round(rivers[i][0]), depth[i]))
    return [rivers[i] for i in order if rivers[i][0] >= minimum]


def varint(out, value):
    while value >= 128:
        out.append(value & 127 | 128)
        value >>= 7
    out.append(value)


def write(path, items):
    """items: (重要度, メルカトルの点の整数の配列)"""
    out = bytearray()
    for importance, points in items:
        varint(out, importance)
        varint(out, len(points))
        for dx, dy in np.diff(points, axis=0, prepend=[[0, 0]]).tolist():
            varint(out, dx * 2 if dx >= 0 else -dx * 2 - 1)
            varint(out, dy * 2 if dy >= 0 else -dy * 2 - 1)
    with open(path, 'wb') as f:
        f.write(out)
    print(f'{os.path.basename(path)}: {len(items)} 件、{len(out) // 1024} KB')


def simplify(points, tolerance, ring=False):
    xy = project(points)
    shape = shapely.Polygon(xy) if ring else shapely.LineString(xy)
    shape = shape.simplify(tolerance)
    if shape.is_empty:
        return None
    xy = np.rint(shapely.get_coordinates(shape.exterior if ring else shape)).astype(int)
    return xy[:-1] if ring else xy


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ('world', 'japan', 'polygons'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--out', default=os.path.join(os.path.dirname(__file__), '..', '..', 'bin', 'geodata'))
    args = parser.parse_args()

    with open(args.polygons, encoding='utf-8') as f:
        land = shapely.from_geojson(f.read())
    tree = shapely.STRtree(shapely.get_parts(land))

    def in_japan(points):
        return [len(tree.query(shapely.Point(p), 'intersects')) > 0 for p in points]

    db = duckdb.connect(config={'memory_limit': '2GB', 'threads': 2, 'preserve_insertion_order': False})

    def rivers(path, minimum, detail):
        # detail: 読み込むときに省いてよい細かさ(度)。世界の川をそのまま読むと、メモリが足りない。
        # 名前ごとの長さの合計が足りないものは、読み込む前に除く。1度は 111km 以下。
        db.execute(f"create or replace view w as select n, geometry from '{path}' where \"class\" = 'river' and n is not null")
        names = collections.defaultdict(float)
        for keep in (False, True):
            rows = []
            cursor = db.execute('select n, geometry from w')
            while batch := cursor.fetchmany(20000):
                shapes = shapely.from_wkb([b[1] for b in batch])
                lines = shapely.get_type_id(shapes) == 1
                for (name, _), shape, line, size in zip(batch, shapes, lines, shapely.length(shapes) * 111.2):
                    if not line:
                        continue
                    if not keep:
                        names[name] += size
                    elif names[name] >= minimum / 2:
                        rows.append((name, shape.simplify(detail) if detail else shape))
        return make_rivers(rows, minimum)

    japan = rivers(args.japan, JAPAN_RIVER_KM, 0)
    japan = [r for r, k in zip(japan, in_japan([r[1][len(r[1]) // 2] for r in japan])) if k]
    world = rivers(args.world, WORLD_RIVER_KM, 0.0005)
    world = [r for r, k in zip(world, in_japan([r[1][len(r[1]) // 2] for r in world])) if not k]
    items = [(round(km), simplify(p, JAPAN_TOLERANCE)) for km, p in japan] + [(round(km), simplify(p, WORLD_TOLERANCE)) for km, p in world]
    write(os.path.join(args.out, 'rivers.dat'), items)
    print(f'  日本 {len(japan)} 本、世界 {len(world)} 本')

    def lakes(path, minimum, tolerance, japanese):
        result = []
        cursor = db.execute(f"select geometry from '{path}' where subtype in ('lake', 'reservoir')")
        while row := cursor.fetchone():
            wkb = row[0]
            shape = shapely.from_wkb(wkb)
            if shape.geom_type not in ('Polygon', 'MultiPolygon'):
                continue
            for part in shapely.get_parts(shape):
                cos = math.cos(math.radians(part.centroid.y))
                area = part.area * 111.2 ** 2 * cos
                if area < minimum or in_japan([(part.centroid.x, part.centroid.y)])[0] != japanese:
                    continue
                ring = simplify(shapely.get_coordinates(part.exterior), tolerance, True)
                if ring is not None and len(ring) >= 3:
                    result.append((round(area * 100), ring))
        return result

    items = lakes(args.japan, JAPAN_LAKE_KM2, JAPAN_TOLERANCE, True) + lakes(args.world, WORLD_LAKE_KM2, WORLD_TOLERANCE, False)
    items.sort(key=lambda i: -i[0])
    write(os.path.join(args.out, 'lakes.dat'), items)


if __name__ == '__main__':
    main()
