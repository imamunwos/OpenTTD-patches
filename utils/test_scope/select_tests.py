#!/usr/bin/env python3
"""git の差分から、必要なビルド、テスト、画面での確認を選んで表示する。方針は docs/test_policy.md を参照。

使い方(リポジトリの中で):
  python3 utils/test_scope/select_tests.py             # px-patch との分岐点から作業ツリーまで
  python3 utils/test_scope/select_tests.py --merge     # 完了時の確認のあとで px-patch が進み、取り込んだとき
  python3 utils/test_scope/select_tests.py --commit X  # 1つのコミット
  python3 utils/test_scope/select_tests.py --all       # 元のリポジトリの更新を取り込んだとき、リリースの前
"""
import argparse
import os
import re
import subprocess
import sys
from dataclasses import dataclass, field

AI_TEST = 'python3 utils/ai_test/run.py --openttd {build}/openttd --out {build}/ai-test/'
AI_RUNS = {
    '標準': AI_TEST + 'standard --maps 4 --years 4',
    '取引先だけ': AI_TEST + 'freight --maps 4 --years 4 --freight 25',
    '照合つき': AI_TEST + 'desync --maps 2 --years 2 --desync 2',
}
OWN_TEST = 'python3 utils/test_scope/test_select_tests.py'

COMMON_SCREENS = '代表の6画面: 上部のボタン、設定、駅、列車一覧、建設、会社の財政'
MAP_SCREENS = '地図の3表示: 地上、地下、高架'
ROTATION = '画面の回転: 4方向'

UNKNOWN = '不明'
BASE = '土台'

# 上から順に調べ、最初に合った区分にする。どれにも合わないファイルは「不明」で、全部を実行する。
AREAS = [
    ('文書', r'^(docs|pxp-docs|\.github)/|^[^/]+\.md$|/README\.md$|^(\.editorconfig|\.gitignore|\.dorpsgek\.yml|Doxyfile\.in)$'),
    ('判定ツール', r'^utils/test_scope/'),
    ('ビルド設定', r'(^|/)CMakeLists\.txt$|^(cmake|docker|os)/|^(Makefile|vcpkg\.json|CPackProperties\.cmake\.in|version_utils\.sh|make_bundle\.sh)$|^build[^/]*\.(sh|ps1)$'),
    ('テスト', r'^(src/tests|regression)/'),
    ('AIとスクリプト', r'^src/(script|ai|game)/(?!.*_gui\.)|^bin/(ai|game)/|^utils/ai_test/'),
    (BASE, r'^src/(core|3rdparty|misc|timer)/|^src/(stdafx|safeguards|openttd|vehicle_base|vehicle_type|base_consist|base_station_base|tile_cmd|tile_type|tile_map|tile_map_extra|tilearea|tilearea_type|map|map_func|map_type|landscape|landscape_type|direction_func|direction_type|track_func|track_type|date|date_func|date_type)\.(cpp|h)$'),
    ('セーブと設定', r'^src/(sl|saveload|settingsgen|table/settings)/|^src/table/settings|^src/(settings|settings_(?!gui|preset_gui)\w+|gamelog\w*|legacy_\w+|load_check)\.(cpp|h)$|^bin/preset/'),
    ('画面', r'^src/(widgets|lang|strgen|blitter|video|spriteloader|fontcache)/|_gui(_\w+)?\.(cpp|h|hpp)$|^src/gui\.h$|^src/table/(sprites|palette\w*|\w*colours|\w+_land|animcursors|autorail|opengl_shader|landscape_sprite|elrail_data|track_data)\.h$'
             r'|^src/os/\w+/(font|string)_|^src/(viewport|window|widget|palette|gfx|sprite|smallmap|zoom|view_rotation|dropdown|slider|textbuf|texteff|fontcache|level_links|picker|tilehighlight|transparency|strings|string|language|livery|screenshot|hotkeys|news|zoning|rain_overlay|weather|plans)\w*\.(cpp|h)$|^media/'),
    ('通信と命令', r'^src/network/|^src/(command\w*|misc_cmd|random_access\w*|derived_state_digest|debug_desync)\.(cpp|h)$'),
    ('マップの生成', r'^src/(genworld|geo_map|heightmap|tgp)\.(cpp|h)$|^bin/geodata/|^utils/geodata/'),
    ('物流', r'^src/linkgraph/|^src/(cargo\w*|economy\w*|town\w*|house\w*|industry\w*|industrytype|subsidy\w*|passenger_\w+|external_city\w*|company\w*|currency\w*)\.(cpp|h)$|^src/table/(build_industry|cargo_const|pricebase|townname)\.h$'),
    ('車両と路線', r'^src/(pathfinder|newgrf)/|^src/(train|roadveh|road|rail|elrail|pbs|signal|programmable_signals|station|roadstop|waypoint|depot|buried|bridge|tunnel|tunnelbridge|terraform|autoslope|extraplanar|elevated|underground|infrastructure|tracerestrict|order|orderlist|timetable|schdispatch|departures|vehicle|vehiclelist|group|ground_vehicle|articulated|autoreplace|tbtr|engine|ship|water|air|aircraft|airport|blueprint|object|tree|clear|landscape|slope|newgrf|effectvehicle|disaster_vehicle|maintenance)(_\w+|s_\w+)?\.(cpp|h)$|^src/(articulated_vehicles|signals?)\.(cpp|h)$'
                   r'|^src/table/(airport\w*|airtypes|engines|railtypes|roadtypes|roadveh_movement|signal_data|train_cmd)\.h$'),
]
AREAS = [(name, re.compile(pattern)) for name, pattern in AREAS]

AI_BY_AREA = {
    '車両と路線': ['標準'],
    '物流': ['標準', '取引先だけ'],
    'セーブと設定': ['標準'],
    '通信と命令': ['照合つき'],
    'AIとスクリプト': ['標準'],
}
NO_BUILD = {'文書', '判定ツール'}
# src の CMakeLists.txt にファイルを足すだけなら、最初からのビルドは要らない
CLEAN_BUILD = re.compile(r'^(CMakeLists\.txt|vcpkg\.json|docker/Dockerfile)$|^cmake/')
MANY_WINDOWS = 6

MAP_DRAWING = re.compile(r'^src/(viewport|level_links|sprite|palette|gfx|tilehighlight|transparency|zoom|zoning|rain_overlay|weather)\w*\.|^src/(blitter|video|spriteloader)/|^src/table/(sprites|palette\w*|\w+_land|landscape_sprite|elrail_data|track_data)\.|^media/')
# window_type.h は、ウィンドウを足すたびに変わるので含めない
SHARED_PARTS = re.compile(r'^src/(?!window_type\.h)(window|widget|palette|gfx|dropdown|slider|textbuf|fontcache|strings|string|language|picker)\w*\.|^src/(blitter|video|fontcache|strgen|spriteloader)/|^src/os/|^src/table/(palette\w*|string_colours|sprites)\.')
AI_CANNOT_DRIVE = re.compile(r'^src/(?!\w+_gui\.)(ship|water|air|aircraft|airport|newgrf_airport)\w*\.|^src/pathfinder/.*(ship|aircraft|water)|^src/table/air')


def classify(path):
    return next((name for name, pattern in AREAS if pattern.search(path)), UNKNOWN)


@dataclass
class Plan:
    areas: dict = field(default_factory=dict)
    full_reasons: list = field(default_factory=list)
    build: str = 'なし'
    commands: list = field(default_factory=list)
    screens: list = field(default_factory=list)
    checks: list = field(default_factory=list)


def select(paths, everything=False, merge=False, build='build'):
    """変更したファイルの一覧から、必要な確認を決める。"""
    plan = Plan()
    for path in sorted(set(paths)):
        plan.areas.setdefault(classify(path), []).append(path)
    areas = set(plan.areas)
    if everything:
        plan.full_reasons.append('--all の指定')
    if UNKNOWN in areas:
        plan.full_reasons.append('区分に当てはまらないファイルの変更')
    if BASE in areas:
        plan.full_reasons.append('全体で使う土台の変更')
    full = bool(plan.full_reasons)

    if '判定ツール' in areas or everything:
        plan.commands.append(OWN_TEST)
    code = full or bool(areas - NO_BUILD)
    if code or (merge and areas):
        plan.build = '最初から' if any(CLEAN_BUILD.search(p) for p in paths) else '通常'
        plan.commands.append(f'cmake --build {build}' + (' --clean-first' if plan.build == '最初から' else ''))
    if code:
        plan.commands.append(f'ctest --test-dir {build} -j4 --output-on-failure')
        runs = {run for area in areas for run in AI_BY_AREA.get(area, [])}
        plan.commands += [cmd.format(build=build) for name, cmd in AI_RUNS.items() if full or merge or name in runs]

    def screen(text):
        if text not in plan.screens:
            plan.screens.append(text)

    if full:
        screen(COMMON_SCREENS)
        screen(MAP_SCREENS)
    for path in plan.areas.get('画面', []):
        if SHARED_PARTS.search(path):
            screen(COMMON_SCREENS)
        if MAP_DRAWING.search(path):
            screen(MAP_SCREENS)
        if path.startswith('src/view_rotation'):
            screen(MAP_SCREENS)
            screen(ROTATION)
        if path.startswith('src/lang/'):
            screen('変えた文言が出る画面を1つ')
    windows = [p for p in plan.areas.get('画面', []) if re.search(r'_gui(_\w+)?\.cpp$', p)]
    if len(windows) > MANY_WINDOWS:
        screen(f'{len(windows)}個の *_gui.cpp のうち、配置や動きを変えたウィンドウ(配色などの一括変更なら代表の6画面でよい)')
    else:
        for path in windows:
            screen(f'{path} のウィンドウのうち、変えたもの')
    if '画面' in areas and not plan.screens:
        screen('変えた表示が出る画面')

    if 'マップの生成' in areas:
        plan.checks.append('新しいゲームと、「実際の地図から作る」のマップを1つずつ生成する')
    if 'セーブと設定' in areas:
        plan.checks.append('変更前の版で作ったセーブを開く')
    if '通信と命令' in areas:
        plan.checks.append('2台をつないで、変えた操作を1回行う')
    if any(AI_CANNOT_DRIVE.search(p) for p in paths):
        plan.checks.append('船や飛行機を実際に走らせる(AIの自動対戦では試されない)')
    if areas & {'車両と路線', '物流', BASE}:
        plan.checks.append('見た目が変わる変更なら、その場所の画面。路面電車に関わる変更なら、実際に走らせる')
    return plan


def git(*args):
    return subprocess.run(['git', *args], check=True, capture_output=True, text=True).stdout


def split(output):
    return [p for p in output.split('\0') if p]


def changed_files(base, commit):
    # 名前の変更は、元と先の両方を変更として扱う
    diff = ['diff', '--name-only', '--no-renames', '-z']
    if commit:
        return split(git(*diff, f'{commit}^1', commit))
    start = git('merge-base', base, 'HEAD').strip()
    return split(git(*diff, start)) + split(git('ls-files', '--others', '--exclude-standard', '-z'))


def render(plan):
    out = ['## 変更した区分', '']
    for area, files in plan.areas.items():
        shown = ', '.join(files[:3]) + (f' ほか{len(files) - 3}件' if len(files) > 3 else '')
        out.append(f'- {area}({len(files)}件): {shown}')
    if not plan.areas:
        out.append('- 変更なし')
    if plan.full_reasons:
        out += ['', '全部を実行します。理由: ' + '、'.join(plan.full_reasons)]
        out += [f'- {p}' for p in plan.areas.get(UNKNOWN, []) + plan.areas.get(BASE, [])]
    out += ['', f'## 実行するコマンド(ビルド: {plan.build})', '']
    out += ['```bash', *plan.commands, '```'] if plan.commands else ['なし']
    out += ['', '## 画面での確認', '']
    out += [f'- [ ] {s}' for s in plan.screens] or ['なし']
    if plan.checks:
        out += ['', '## そのほかの確認', ''] + [f'- [ ] {c}' for c in plan.checks]
    return '\n'.join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--base', default='origin/px-patch', help='比べる相手のブランチ')
    parser.add_argument('--build-dir', default='build', help='ビルド先のフォルダ')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--commit', help='このコミット(マージなら取り込んだ分)だけを対象にする')
    mode.add_argument('--merge', action='store_true', help='px-patch の更新を取り込んだあと、マージの前に使う。自動の確認をすべて選ぶ(px-patch が進んでいなければ不要)')
    mode.add_argument('--all', action='store_true', help='差分に関係なく、全部を選ぶ')
    args = parser.parse_args()
    try:
        os.chdir(git('rev-parse', '--show-toplevel').strip())
        paths = changed_files(args.base, args.commit)
    except subprocess.CalledProcessError as error:
        sys.exit(f'git の実行に失敗しました: {error.stderr.strip()}')
    print(render(select(paths, everything=args.all, merge=args.merge, build=args.build_dir)))


if __name__ == '__main__':
    main()
