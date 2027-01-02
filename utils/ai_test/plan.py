#!/usr/bin/env python3
"""計画どおりに線路を敷く AI (PlanAI) を、計画を描いた小さな地図で画面なしで動かす。使い方は docs/plan_ai.md を参照。"""

import argparse
import collections
import concurrent.futures
import json
import math
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import time
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
SIZE = 256
LEVELS = 30  # 地図の高さの上限
EVENT = re.compile(r'\[I\] PLAI\|([a-z_]+)(.*)')
FATAL = re.compile(r'(\[squirrel\]|The script died|Assertion|assert|Crash encountered|NOT_REACHED|desync error)', re.I)


def ridge(position, middle, height, flat=0):
    """尾根の高さ。1マスに1段ずつ上がる。"""
    return max(0, height - max(0, round(abs(position - middle)) - flat))


def scenario_flat():
    """平地。曲がりくねった線。町も置く。"""
    line = [(round(128 + 50 * math.sin(c / 30)), c) for c in range(15, 241, 6)]
    return {'line': [line], 'towns': [line[2], line[11], line[20], line[28], line[35]]}


def scenario_hills():
    """なだらかな坂が続く土地。"""
    line = [(60 + c // 3, c) for c in range(15, 241, 9)]
    return {'line': [line], 'towns': [line[1], line[8], line[15], line[23]],
            'height': lambda r, c: 4 + round(3 * math.sin(c / 13) + 2 * math.sin(r / 17))}


def scenario_river():
    """川が2本ある。線は5つに分けて描いてあり、向きもばらばら。"""
    line = [(100 + c // 4, c) for c in range(15, 241, 9)]
    parts = [line[i:i + 6] for i in range(0, len(line) - 1, 5)]
    return {'line': [part[::-1] if i % 2 else part for i, part in enumerate(parts)], 'towns': [line[1], line[9], line[17], line[24]],
            'water': lambda r, c: abs(c - 60 - round(4 * math.sin(r / 9))) <= 1 or abs(c - 205 + r // 8) <= 2}


def scenario_mountain():
    """高さ9の山が線をさえぎる。"""
    line = [(128, 15), (128, 240)]
    return {'line': [line], 'towns': [(125, 40), (131, 90), (126, 170), (130, 225)],
            'height': lambda r, c: 2 + max(ridge(c, 62, 9, 1), ridge(c, 130, 5, 8))}


def scenario_lake():
    """主な線は広い湖を通るので敷けない。もう1本は敷ける。"""
    return {'line': [[(80, 20), (80, 236)], [(200, 30), (200, 110), (170, 150), (170, 225)]], 'towns': [(78, 35), (82, 220), (198, 45), (198, 105), (172, 210)],
            'water': lambda r, c: c in range(70, 190) and r in range(20, 130)}


SCENARIOS = {name[len('scenario_'):]: function for name, function in list(globals().items()) if name.startswith('scenario_')}


def png(rows):
    """白黒の画像。"""
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', len(rows[0]), len(rows), 8, 0, 0, 0, 0)) + \
        chunk(b'IDAT', zlib.compress(b''.join(b'\0' + bytes(row) for row in rows))) + chunk(b'IEND', b'')


def write_map(folder, scene):
    """「実際の地図から作る」が保存するものと同じ形式の地図。位置は (行, 列) で、行はゲームの x、列は y にあたる。"""
    height = scene.get('height', lambda r, c: 2)
    water = scene.get('water', lambda r, c: False)
    levels = [[max(1, height(r, c)) for c in range(SIZE)] for r in range(SIZE)]
    base = folder / 'geo_plan'
    base.with_suffix('.png').write_bytes(png([[1 + math.ceil((level - 1) * 255 / LEVELS) for level in row] for row in levels]))
    towns = [{'name': f'町{i + 1}', 'population': 2500 - 300 * i, 'city': False, 'x': r / SIZE, 'y': c / SIZE} for i, (r, c) in enumerate(scene['towns'])]
    base.with_suffix('.json').write_text(json.dumps(towns))
    size = {'rows': SIZE, 'cols': SIZE, 'height_levels': LEVELS}
    runs, last = [0], False
    for r in range(SIZE):
        for c in range(SIZE):
            wet = bool(water(r, c))
            if wet != last:
                runs.append(0)
                last = wet
            runs[-1] += 1
    base.with_suffix('.water').write_text(json.dumps({**size, 'runs': runs}))
    lines = [[r * SIZE + c for r, c in line] for line in scene['line']]
    base.with_suffix('.features').write_text(json.dumps({**size, 'runs': [], 'roads': [], 'railways': [lines, []]}))
    return base.with_suffix('.png')


def config(args, info):
    return f'''[misc]
language = japanese.lng
[gui]
autosave_interval = 0
autosave_on_exit = true
threaded_saves = false
[game_creation]
map_x = {info['rows'].bit_length() - 1}
map_y = {info['cols'].bit_length() - 1}
landscape = temperate
starting_year = {args.start}
heightmap_rotation = 1
heightmap_height = {info['height_levels']}
[difficulty]
max_no_competitors = 1
competitors_interval = 0
max_loan = {args.loan}
vehicle_breakdowns = 1
disasters = false
economy = false
[economy]
inflation = false
[construction]
map_height_limit = {max(30, info['height_levels'])}
[vehicle]
never_expire_vehicles = true
[ai_players]
PlanAI =
'''


def play(args, folder, name, load, days):
    """1回起動して、ログを返す。"""
    log = folder / f'{name}.log'
    command = [str(args.openttd), '-v', 'null:until_exit', '-s', 'null', '-m', 'null', '-x', '-Q', '-c', str(folder / 'openttd.cfg'),
               '-I', args.graphics, '-J', str(days), '-d', 'script=4', '-g', str(load)] + (['-G', str(args.seed)] if load.suffix == '.png' else [])
    with log.open('w') as out:
        try:
            code = subprocess.run(command, cwd=folder, stdout=out, stderr=subprocess.STDOUT, timeout=args.timeout).returncode
        except subprocess.TimeoutExpired:
            code = 'timeout'
    return code, log.read_text(errors='replace').splitlines()


def check(args, name):
    """1つの地図。途中でセーブして読み直し、続きを進める。"""
    folder = args.out / pathlib.Path(name).stem
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    start = time.time()
    if name in SCENARIOS:
        picture = write_map(folder, SCENARIOS[name]())
    else:
        source = pathlib.Path(name)
        for file in source.parent.glob(source.stem + '.*'):
            shutil.copy(file, folder)
        picture = folder / source.name
    (folder / 'openttd.cfg').write_text(config(args, json.loads(picture.with_name(picture.stem + '.water').read_text())))
    days = args.years * 365 // 2
    problems, events = [], collections.defaultdict(list)
    load = picture
    for run in ('play', 'reload'):
        code, lines = play(args, folder, run, load, days)
        if code != 0:
            problems.append(f'{run}: 終了コード {code}')
        problems += [f'{run}: {line.strip()}' for line in lines if FATAL.search(line)][:10]
        for line in lines:
            if match := EVENT.search(line):
                events[match[1]].append(dict(part.split('=', 1) for part in match[2].split('|') if '=' in part))
        saves = list((folder / 'save').rglob('exit.sav'))
        if not saves:
            problems.append(f'{run}: セーブができなかった')
            break
        load = folder / f'{run}.sav'
        shutil.move(saves[0], load)
    if len(events['start']) == 2 and events['start'][1].get('loaded') != '1':
        problems.append('読み直したあと、路線を覚えていない')
    for need, text in (('built', '線路を敷けなかった'), ('train', '列車を買えなかった'), ('running', '列車が利益を出していない'),
                       ('served', '列車がすべての駅を回っていない')):
        if not events[need]:
            problems.append(text)
    for bad, text in (('crashed', '事故'), ('lost', '列車が道に迷った')):
        problems += [f'{text}: {event}' for event in events[bad]]
    return {'name': name, 'problems': problems, 'events': events, 'seconds': round(time.time() - start)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--openttd', type=pathlib.Path, default=ROOT / 'build' / 'openttd', help='ビルドした openttd')
    parser.add_argument('--out', type=pathlib.Path, default=ROOT / 'build' / 'plan-ai-test', help='結果を置くフォルダ')
    parser.add_argument('--only', choices=SCENARIOS, action='append', help='この地図だけ。何度でも書ける')
    parser.add_argument('--map', action='append', help='「実際の地図から作る」が保存したハイトマップ(geo_*.png)で試す')
    parser.add_argument('--years', type=int, default=8, help='進める年数')
    parser.add_argument('--seed', type=int, default=1, help='町の形などを決める種')
    parser.add_argument('--start', type=int, default=1990, help='始める年')
    parser.add_argument('--loan', type=int, default=500000, help='借りられる額の上限')
    parser.add_argument('--graphics', default='OpenGFX')
    parser.add_argument('--jobs', type=int, default=5, help='同時に動かす地図の数')
    parser.add_argument('--timeout', type=int, default=1200, help='1回の起動の制限時間(秒)')
    args = parser.parse_args()
    args.openttd = args.openttd.resolve()
    args.out = args.out.resolve()
    if not args.openttd.is_file():
        parser.error(f'{args.openttd} がありません。先にビルドするか --openttd で指定してください')

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda name: check(args, name), args.map or args.only or SCENARIOS))
    for result in results:
        events = result['events']
        tracks = events['built'] + events['extended']
        print(f"{result['name']}: {'失敗' if result['problems'] else '成功'} ({result['seconds']} 秒) 駅 {len(tracks) + 1 if tracks else 0}、"
              f"橋 {sum(int(t['bridges']) for t in tracks)}、トンネル {sum(int(t['tunnels']) for t in tracks)}、"
              f"計画からのずれ 最大 {max((int(t['far']) for t in tracks), default='-')} マス、見送った線 {len(events['skipped'])}")
        for problem in result['problems']:
            print('  ' + problem)
    return any(result['problems'] for result in results)


if __name__ == '__main__':
    sys.exit(main())
