#!/usr/bin/env python3
"""新機能を使う AI (NewFeatureAI) どうしを画面なしで対戦させ、結果をまとめる。使い方は docs/ai_test.md を参照。"""

import argparse
import codecs
import collections
import concurrent.futures
import json
import pathlib
import re
import shutil
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]

# AI が使うはずの機能。使われなかったものは、まとめに「未使用」として出る。
FEATURES = {
    'deck_road': '高架の道路', 'deck_road_curve': '高架の道路のカーブ', 'deck_rail': '高架の線路', 'deck_rail_curve': '高架の線路のカーブ',
    'deck_slope_road': '高架どうしの坂(道路)', 'deck_slope_rail': '高架どうしの坂(線路)',
    'ground_to_deck_road': '地上と高架の坂(道路)', 'ground_to_deck_rail': '地上と高架の坂(線路)',
    'deck_stop': '高架の停留所', 'deck_platform': '高架のホーム', 'deck_depot': '高架の車庫', 'deck_signal': '高架の信号',
    'deck_to_bridge': '高架と道路橋の平らな接続',
    'under_road': '地下の道路', 'under_road_curve': '地下の道路のカーブ', 'under_rail': '地下の線路', 'under_rail_curve': '地下の線路のカーブ',
    'under_slope_road': '地下の坂(道路)', 'under_slope_rail': '地下の坂(線路)',
    'flat_entrance_road': '平地の地下入口(道路)', 'flat_entrance_rail': '平地の地下入口(線路)',
    'portal_road': '斜面の坑口(道路)', 'portal_rail': '斜面の坑口(線路)',
    'under_stop': '地下の停留所', 'under_platform': '地下のホーム', 'under_depot': '地下の車庫', 'under_signal': '地下の信号',
    'dug_road': '垂直掘り(道路)', 'dug_rail': '垂直掘り(線路)',
    'layered_tram': '高架と地下の路面電車',
    'town_destination': '行き先の町', 'industry_partner': '貨物の取引先',
    'remove_road': '路線の撤去(道路)', 'remove_rail': '路線の撤去(鉄道)',
}

# 見つかったら失敗とする出来事と、その意味。
PROBLEMS = {
    'crashed': '車両の事故', 'stuck': '120日以上動かない車両', 'depot_not_reached': '車庫に着けない車両',
    'depot_refused': '車庫へ向かえない車両', 'remove_failed': '撤去できないマス', 'no_delivery': '一度も運べない路線',
}
# 記録だけする出来事。ほかの会社と場所を取り合うと起きる。
NOTES = {'build_failed': '建設の途中での失敗', 'lost': '道に迷った車両', 'skipped': '見送った計画', 'no_cargo': '両端に着くのに客や荷物がない路線'}

EVENT = re.compile(r'\[(\d+)\] \[I\] NFAI\|([a-z_]+)(.*)')
FATAL = re.compile(r'(\[squirrel\]|The script died|Assertion|assert|Crash encountered|\[desync:0\]|desync error|Sync error|NOT_REACHED|CACHE MISMATCH|cache mismatch)', re.I)


def scripts_without_bom():
    """日本語を含むのに先頭に BOM がないスクリプト。ゲームは BOM がないと1バイトを1文字として読み、日本語が文字化けする。"""
    texts = {path: path.read_bytes() for path in sorted((ROOT / 'bin' / 'ai' / 'NewFeatureAI').glob('*.nut'))}
    return [path.name for path, text in texts.items() if not text.isascii() and not text.startswith(codecs.BOM_UTF8)]


def config(args, seed):
    """openttd.cfg の内容。"""
    ai = f'usage={args.usage},focus={args.focus},max_lines={args.lines},renew_years={args.renew}'
    others = [name for name in (args.rival or [])]
    names = [f'NewFeatureAI = {ai}'] * args.ais + [f'"{name}" =' for name in others]
    return f'''[misc]
language = english.lng
[gui]
autosave_interval = 0
autosave_on_exit = {str(args.reload).lower()}
pause_on_newgame = false
threaded_saves = false
[game_creation]
map_x = {args.size}
map_y = {args.size}
landscape = {args.landscape}
starting_year = {args.start}
generation_seed = {seed}
[difficulty]
max_no_competitors = {len(names)}
competitors_interval = 0
infinite_money = true
vehicle_breakdowns = {1 if args.breakdowns else 0}
terrain_type = {args.terrain}
disasters = false
economy = false
[economy]
inflation = false
[vehicle]
never_expire_vehicles = true
[linkgraph]
distribution_pax = {args.passengers}
distribution_mail = {args.passengers}
distribution_default = {args.freight}
recalc_time = 4
recalc_interval = 4
[script]
script_max_opcode_till_suspend = 100000
[ai_players]
''' + '\n'.join(names) + '\n'


def play(args, folder, name, days, load=None):
    """1回起動して、ログの行と終了コードを返す。"""
    log = folder / f'{name}.log'
    command = [str(args.openttd), '-v', 'null:until_exit', '-s', 'null', '-m', 'null', '-x', '-Q', '-c', str(folder / 'openttd.cfg'),
               '-I', args.graphics, '-J', str(days), '-d', f'script=4,desync={args.desync}'] + (['-g', str(load)] if load else ['-g', '-G', str(args.seed_of[folder])])
    start = time.time()
    with log.open('w') as out:
        try:
            code = subprocess.run(command, cwd=folder, stdout=out, stderr=subprocess.STDOUT, timeout=args.timeout).returncode
        except subprocess.TimeoutExpired:
            code = 'timeout'
    return {'name': name, 'code': code, 'seconds': round(time.time() - start), 'log': str(log), 'lines': log.read_text(errors='replace').splitlines()}


def analyse(run, result):
    """ログの出来事を結果に足す。"""
    if run['code'] != 0:
        result['fatal'].append(f"{run['name']}: 終了コード {run['code']}")
    if not any('Quitting as day limit reached' in line for line in run['lines']):
        result['fatal'].append(f"{run['name']}: 予定の日数まで進まなかった")
    for line in run['lines']:
        match = EVENT.search(line)
        if match is None:
            if FATAL.search(line) and len(result['fatal']) < 30:
                result['fatal'].append(f"{run['name']}: {line.strip()}")
            continue
        company, event, rest = match.groups()
        fields = dict(part.split('=', 1) for part in rest.split('|') if '=' in part)
        if event == 'used':
            result['features'][fields['feature']] += 1
        else:
            result['events'].append({'company': int(company), 'event': event, 'run': run['name'], **fields})


def match(args, seed):
    """1つの地図での対戦。"""
    folder = args.out / f'seed-{seed}'
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    (folder / 'openttd.cfg').write_text(config(args, seed))

    args.seed_of[folder] = seed
    result = {'seed': seed, 'fatal': [], 'features': collections.Counter(), 'events': [], 'seconds': 0}
    days = args.years * 365
    runs = [play(args, folder, 'play', days // 2 if args.reload else days)]
    if args.reload and runs[0]['code'] == 0:
        saves = list((folder / 'save').rglob('exit.sav'))
        if saves:
            runs.append(play(args, folder, 'reload', days - days // 2, saves[0]))
        else:
            result['fatal'].append('途中のセーブができなかった')
    for run in runs:
        analyse(run, result)
        result['seconds'] += run['seconds']
    starts = {event['company'] for event in result['events'] if event['event'] == 'start'}
    if len(starts) < args.ais:
        result['fatal'].append(f'始まった AI が {len(starts)} 社だけ({args.ais} 社のはず)')
    result['problems'] = [event for event in result['events'] if event['event'] in PROBLEMS]
    return result


def describe(event):
    return ', '.join(f'{key}={value}' for key, value in event.items() if key not in ('event', 'run', 'route'))


def summary(args, results):
    """人が読むまとめ(Markdown)。"""
    features = sum((result['features'] for result in results), collections.Counter())
    events = collections.Counter(event['event'] for result in results for event in result['events'])
    out = ['# AI 対戦テストの結果', '',
           f'- 地図 {len(results)} 枚、1枚あたり AI {args.ais} 社、{args.years} 年、新機能を使う度合い {args.usage}' + ('(半分でセーブして読み直し)' if args.reload else ''),
           f"- 完成した路線 {events['built']}、運べた路線 {events['running']}、撤去した路線 {events['removed']}", '',
           '| 地図の種 | 判定 | 完成 | 運べた | 撤去 | 問題 | 秒 |', '|---|---|---|---|---|---|---|']
    for result in results:
        count = collections.Counter(event['event'] for event in result['events'])
        verdict = '失敗' if result['fatal'] or result['problems'] else '成功'
        out.append(f"| {result['seed']} | {verdict} | {count['built']} | {count['running']} | {count['removed']} | {len(result['fatal']) + len(result['problems'])} | {result['seconds']} |")

    out += ['', '## 問題', '']
    found = False
    for result in results:
        for text in result['fatal']:
            out.append(f"- 種 {result['seed']}: {text}")
            found = True
        for event in result['problems']:
            out.append(f"- 種 {result['seed']}: {PROBLEMS[event['event']]}({event['run']}: {describe(event)})")
            found = True
    if not found:
        out.append('なし')

    out += ['', '## 使った機能', '', '| 機能 | 回数 |', '|---|---|']
    out += [f"| {label} | {features[key] or '未使用'} |" for key, label in FEATURES.items()]
    out += ['', '## 参考: 失敗とは数えない記録', '']
    for name, label in NOTES.items():
        kinds = collections.Counter(' / '.join(filter(None, (event.get('plan', event.get('line')), re.sub(r'\d+,\d+|level -?\d+', '…', event.get('step', '')), event.get('error'))))
                                    for result in results for event in result['events'] if event['event'] == name)
        out.append(f'- {label}: {events[name]}')
        out += [f'  - {kind}: {count}' for kind, count in kinds.most_common(12)]
    return '\n'.join(out) + '\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--openttd', type=pathlib.Path, default=ROOT / 'build' / 'openttd', help='ビルドした openttd')
    parser.add_argument('--out', type=pathlib.Path, default=ROOT / 'build' / 'ai-test', help='結果を置くフォルダ')
    parser.add_argument('--ais', type=int, default=4, help='1枚の地図で対戦する NewFeatureAI の数')
    parser.add_argument('--rival', action='append', help='一緒に参加させるほかの AI の名前(入手済みのもの)')
    parser.add_argument('--maps', type=int, default=4, help='地図の枚数')
    parser.add_argument('--seed', type=int, default=1, help='最初の地図の種。続きは1ずつ増える')
    parser.add_argument('--years', type=int, default=8, help='進める年数')
    parser.add_argument('--start', type=int, default=2000, help='始める年')
    parser.add_argument('--size', type=int, default=8, help='地図の一辺(2の何乗か)')
    parser.add_argument('--landscape', default='temperate', choices=['temperate', 'arctic', 'tropic', 'toyland'])
    parser.add_argument('--terrain', type=int, default=1, help='地形(0 とても平ら〜4)')
    parser.add_argument('--passengers', type=int, default=23, help='旅客と郵便の行先分配法の番号(0 無効、23 行き先の町を決める)')
    parser.add_argument('--freight', type=int, default=24, help='貨物の行先分配法の番号(0 無効、24 取引先を優先、25 取引先だけに送る)')
    parser.add_argument('--focus', type=int, default=0, choices=[0, 1, 2], help='0 すべて、1 高架中心、2 地下中心')
    parser.add_argument('--usage', type=int, default=4, choices=range(5), help='新機能を使う度合い。0 使わない、1 必要なときだけ、2 ときどき、3 よく使う、4 いつも使う')
    parser.add_argument('--lines', type=int, default=8, help='1社が同時に持つ路線の数')
    parser.add_argument('--renew', type=int, default=3, help='撤去して作り直すまでの年数')
    parser.add_argument('--breakdowns', action='store_true', help='車両の故障を起こす')
    parser.add_argument('--no-reload', dest='reload', action='store_false', help='途中のセーブと読み直しをしない')
    parser.add_argument('--desync', type=int, default=0, help='内部データの照合の細かさ(2にすると遅い)')
    parser.add_argument('--graphics', default='OpenGFX')
    parser.add_argument('--jobs', type=int, default=4, help='同時に動かす地図の数')
    parser.add_argument('--timeout', type=int, default=3600, help='1回の起動の制限時間(秒)')
    args = parser.parse_args()
    args.openttd = args.openttd.resolve()
    args.out = args.out.resolve()
    if not args.openttd.is_file():
        parser.error(f'{args.openttd} がありません。先にビルドするか --openttd で指定してください')

    if scripts_without_bom():
        parser.error(f"{', '.join(scripts_without_bom())} は日本語を含むので、BOM 付きの UTF-8 で保存してください")

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        args.seed_of = {}
        results = list(pool.map(lambda seed: match(args, seed), range(args.seed, args.seed + args.maps)))
    report = summary(args, results)
    (args.out / 'report.md').write_text(report)
    (args.out / 'report.json').write_text(json.dumps(results, ensure_ascii=False, indent=1))
    print(report)
    return any(result['fatal'] or result['problems'] for result in results)


if __name__ == '__main__':
    sys.exit(main())
