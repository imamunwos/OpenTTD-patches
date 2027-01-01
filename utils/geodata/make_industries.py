#!/usr/bin/env python3
"""「実際の地図から作る」で使う、実際の発電所、工場、鉱山の位置(bin/geodata/industries.tsv)を作る。

入力は fetch_overture.py の plants と industrial(出典と利用条件は bin/geodata/README.md を参照)。
出力の列は、種類、緯度、経度。種類は src/geo_map.h の GeoIndustryKind の順。
近くにある同じ種類のものは1つにまとめ、種類ごとに大きいものから並べる。
"""

import argparse
import collections
import math
import os
import re

import duckdb

POWER, REFINERY, STEEL, PAPER, SAWMILL, MINE, FACTORY = range(7)
FUELS = re.compile('coal|gas|oil|nuclear|diesel|biomass|waste|peat')
TAGS = [
    (REFINERY, re.compile('refinery|^oil|petroleum|petrochemical|natural_gas')),
    (STEEL, re.compile('steel|iron|aluminium|aluminum|smelter|metallurg|foundry')),
    (PAPER, re.compile('paper|pulp|cellulose')),
    (SAWMILL, re.compile('sawmill|timber|wood|lumber')),
    (MINE, re.compile('^mine|mining|colliery|coal_mine')),
    (FACTORY, re.compile('factory|manufactur|machine_shop|chemical|cement|food|automotive|car|brewery|shipyard|textile|electronics|glass|plastic')),
]
NAMES = [
    (REFINERY, re.compile('製油所|石油.*(基地|工場)|refinery|raffinerie|refiner[ií]a|НПЗ', re.I)),
    (STEEL, re.compile('製鉄|製鋼|steel ?(works|mill|plant)|stahlwerk|aciérie|acciaieria|металлургический', re.I)),
    (PAPER, re.compile('製紙|paper mill|papierfabrik|papeterie', re.I)),
    (SAWMILL, re.compile('製材|sawmill|sägewerk|scierie', re.I)),
    (MINE, re.compile('鉱山|鉱業所|炭鉱|炭砿|coal mine|colliery|tagebau', re.I)),
]
# 1辺がこの長さ(km)のます目ごとに、種類ごとに1つ残す。名前や用途の分からない工業用地は、広いものだけを使う。
GRID_KM = {POWER: 2, REFINERY: 3, STEEL: 3, PAPER: 3, SAWMILL: 3, MINE: 3, FACTORY: 4}
MIN_QUARRY_KM2, MIN_INDUSTRIAL_KM2 = 0.15, 0.6


def classify(kind, name, tags, area):
    if kind == 'plant':
        return POWER if FUELS.search(tags.get('plant:source', '')) else None
    if kind == 'quarry':
        return MINE if area >= MIN_QUARRY_KM2 or tags.get('resource') in ('coal', 'iron_ore', 'copper', 'gold') else None
    if FUELS.search(tags.get('plant:source', '')):
        return POWER
    if 'plant:source' in tags:
        return None
    for patterns, text in ((NAMES, name or ''), (TAGS, tags.get('industrial', '')), (TAGS, tags.get('product', ''))):
        for result, pattern in patterns:
            if text and pattern.search(text):
                return result
    if tags.get('industrial') in ('depot', 'warehouse', 'port', 'scrap_yard', 'storage', 'logistics', 'water', 'agriculture'):
        return None
    return FACTORY if kind == 'works' or area >= MIN_INDUSTRIAL_KM2 else None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--plants', required=True)
    parser.add_argument('--industrial', required=True)
    parser.add_argument('--out', default=os.path.join(os.path.dirname(__file__), '..', '..', 'bin', 'geodata'))
    args = parser.parse_args()

    best = {}
    db = duckdb.connect()
    for path in (args.plants, args.industrial):
        cursor = db.execute(f"""select "class", n, tags, bbox.xmin, bbox.xmax, bbox.ymin, bbox.ymax from '{path}' where "class" <> 'port'""")
        while rows := cursor.fetchmany(50000):
            for kind, name, tags, x0, x1, y0, y1 in rows:
                lat, lon = (y0 + y1) / 2, (x0 + x1) / 2
                cos = math.cos(math.radians(lat))
                area = (x1 - x0) * (y1 - y0) * cos * 111.2 ** 2  # 外接する長方形の面積
                result = classify(kind, name, dict(tags or {}), area)
                if result is None:
                    continue
                size = GRID_KM[result] / 111.2
                row = math.floor(lat / size)
                key = (result, row, math.floor(lon * math.cos(math.radians(row * size)) / size))
                if key not in best or area > best[key][0]:
                    best[key] = (area, lat, lon)
    items = sorted((key[0], -area, lat, lon) for key, (area, lat, lon) in best.items())
    with open(os.path.join(args.out, 'industries.tsv'), 'w', encoding='utf-8', newline='\n') as out:
        for kind, _, lat, lon in items:
            out.write(f'{kind}\t{lat:.3f}\t{lon:.3f}\n')
    print(len(items), '件', dict(collections.Counter(i[0] for i in items)))
    print('日本の周り', dict(collections.Counter(i[0] for i in items if 30 < i[2] < 45.6 and 129.5 < i[3] < 146)))


if __name__ == '__main__':
    main()
