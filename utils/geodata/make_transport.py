#!/usr/bin/env python3
"""「実際の地図から作る」で使う道路と鉄道(bin/geodata/roads.dat、railways.dat)を作る。

入力(出典と利用条件は bin/geodata/README.md を参照):
  --japan     Overture Maps の transportation/segment から、日本の周りを抜き出した parquet(fetch_overture.py transport)
  --roads     Natural Earth の ne_10m_roads(.shp の前まで)
  --railways  Natural Earth の ne_10m_railroads(.shp の前まで)
  --polygons  市区町村の境界(日本にあるかどうかの判定に使う)

出力の形は make_water.py と同じ。重要度は、道路では 1: 高速道路、2: 国道など、3: 主要な地方道、
鉄道では 1: 幹線、2: そのほか。重要なものから、同じ重要度では長いものから並ぶ。
"""

import argparse
import collections
import os
import re
import sys

import duckdb
import numpy as np
import shapefile
import shapely
import shapely.ops

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from make_water import length_km, simplify, write  # noqa: E402

JAPAN_TOLERANCE, WORLD_TOLERANCE = 2, 20  # 単位は 2^-21(赤道で約19m)
MINIMUM_KM = 1
ROADS = {'motorway': 1, 'trunk': 2, 'primary': 3}
# 駅や車両基地の中の線路
YARD = re.compile('側線|引込|引き込み|構内|入出庫|車庫|留置|専用線|保存|渡り線|基地')


def merge(groups):
    """(重要度, 名前) ごとの線をつなぎ、長い順の (重要度, 点) を返す。"""
    result = []
    for (rank, _), lines in groups.items():
        for line in shapely.get_parts(shapely.line_merge(shapely.multilinestrings(lines))):
            points = shapely.get_coordinates(line)
            size = length_km(points)
            if size >= MINIMUM_KM:
                result.append((rank, size, points))
    return result


def drop_duplicates(items, distance):
    """先に並ぶ線のすぐ横を走る部分(反対向きの車線、複線のもう1本)を除く。distance の単位は度。"""
    lines = [shapely.LineString(p) for _, _, p in items]
    tree = shapely.STRtree(lines)
    result = []
    for i, (rank, _, _) in enumerate(items):
        near = [j for j in tree.query(lines[i], 'dwithin', distance) if j < i]
        rest = lines[i]
        if near:
            rest = rest.difference(shapely.union_all([shapely.buffer(lines[j].simplify(distance / 8), distance, quad_segs=2) for j in near]))
        for part in shapely.get_parts(rest):
            points = shapely.get_coordinates(part)
            if len(points) >= 2 and (size := length_km(points)) >= MINIMUM_KM:
                result.append((rank, size, points))
    return result


def order(items):
    return sorted(items, key=lambda i: (i[0], -i[1]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ('japan', 'roads', 'railways', 'polygons'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--out', default=os.path.join(os.path.dirname(__file__), '..', '..', 'bin', 'geodata'))
    args = parser.parse_args()

    with open(args.polygons, encoding='utf-8') as f:
        tree = shapely.STRtree(shapely.get_parts(shapely.from_geojson(f.read())))

    def in_japan(points):
        return len(tree.query(shapely.Point(points[len(points) // 2]), 'intersects')) > 0

    def select(items, japanese):
        return [i for i in items if in_japan(i[2]) == japanese]

    def finish(name, japan, world):
        result = []
        for items, tolerance in ((japan, JAPAN_TOLERANCE), (world, WORLD_TOLERANCE)):
            result += [(rank, size, simplify(points, tolerance)) for rank, size, points in items]
        write(os.path.join(args.out, name), [(rank, points) for rank, _, points in order(result)])
        print(f'  日本 {len(japan)} 本 {sum(i[1] for i in japan):.0f}km、世界 {len(world)} 本 {sum(i[1] for i in world):.0f}km', flush=True)

    db = duckdb.connect()
    groups = collections.defaultdict(list)
    for kind, name, geometry in db.execute(f"""select "class", n, geometry from '{args.japan}'
            where subtype = 'road' and "class" in ('motorway', 'trunk', 'primary') and subclass is null""").fetchall():
        groups[ROADS[kind], None].append(shapely.from_wkb(geometry))
    japan = drop_duplicates(order(select(merge(groups), True)), 0.0005)
    groups = collections.defaultdict(list)
    for item in shapefile.Reader(args.roads).iterShapeRecords():
        kind, rank = item.record['type'], item.record['scalerank']
        if 'Ferry' in kind or kind == 'Track' or not item.shape.points:
            continue
        rank = 1 if item.record['expressway'] or kind == 'Major Highway' else 2 if kind in ('Secondary Highway', 'Beltway', 'Bypass') or rank <= 6 else 3
        for part in shapely.get_parts(shapely.geometry.shape(item.shape.__geo_interface__)):
            groups[rank, None].append(part)
    finish('roads.dat', japan, select(merge(groups), False))

    groups = collections.defaultdict(list)
    sizes = collections.Counter()
    for name, flags, geometry in db.execute(f"""select n, rail_flags, geometry from '{args.japan}'
            where subtype = 'rail' and "class" in ('standard_gauge', 'narrow_gauge', 'unknown') and n is not null""").fetchall():
        if YARD.search(name) or any(v in ('is_abandoned', 'is_disused') for flag in flags or () for v in flag['values']):
            continue
        line = shapely.from_wkb(geometry)
        groups[name].append(line)
        sizes[name] += length_km(shapely.get_coordinates(line))
    # 複線は2本で数えるので、合計100kmは、50kmほどの複線の路線
    japan = merge({(1 if sizes[name] >= 100 else 2, name): lines for name, lines in groups.items()})
    japan = drop_duplicates(order(select(japan, True)), 0.0004)
    groups = collections.defaultdict(list)
    for item in shapefile.Reader(args.railways).iterShapeRecords():
        if item.shape.points:
            for part in shapely.get_parts(shapely.geometry.shape(item.shape.__geo_interface__)):
                groups[1 if item.record['scalerank'] <= 8 else 2, None].append(part)
    finish('railways.dat', japan, select(merge(groups), False))


if __name__ == '__main__':
    main()
