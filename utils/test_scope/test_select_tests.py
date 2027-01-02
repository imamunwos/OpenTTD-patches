#!/usr/bin/env python3
"""select_tests.py のテスト。実行: python3 utils/test_scope/test_select_tests.py"""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent / 'select_tests.py'
sys.dont_write_bytecode = True
sys.path.insert(0, str(SCRIPT.parent))
from select_tests import AI_RUNS, COMMON_SCREENS, MAP_SCREENS, ROTATION, classify, select  # noqa: E402


def ai_runs(plan):
    """選ばれた AI の自動対戦の名前"""
    return {name for name, cmd in AI_RUNS.items() if cmd.format(build='build') in plan.commands}


def has_ctest(plan):
    return any(c.startswith('ctest') for c in plan.commands)


class Classify(unittest.TestCase):
    def test_areas(self):
        for path, area in {
            'docs/ai_test.md': '文書', 'README.md': '文書',
            'utils/test_scope/select_tests.py': '判定ツール',
            'src/CMakeLists.txt': 'ビルド設定', 'docker/build.sh': 'ビルド設定',
            'src/tests/train_decouple.cpp': 'テスト',
            'src/script/api/script_layer.cpp': 'AIとスクリプト', 'bin/ai/NewFeatureAI/main.nut': 'AIとスクリプト',
            'src/core/bitmath_func.hpp': '土台', 'src/vehicle_base.h': '土台',
            'src/sl/station_sl.cpp': 'セーブと設定', 'src/settings_type.h': 'セーブと設定', 'bin/preset/03_japan.cfg': 'セーブと設定',
            'src/gui.h': '画面', 'src/town_gui.cpp': '画面', 'src/settings_gui.cpp': '画面', 'src/network/network_gui.cpp': '画面',
            'src/script/script_gui.cpp': '画面', 'src/lang/japanese.txt': '画面', 'src/viewport.cpp': '画面',
            'src/network/network_server.cpp': '通信と命令', 'src/command.cpp': '通信と命令',
            'src/town_destination.cpp': '物流', 'src/linkgraph/mcf.cpp': '物流',
            'src/train_cmd.cpp': '車両と路線', 'src/elevated_rail.cpp': '車両と路線', 'src/pathfinder/yapf/yapf_rail.cpp': '車両と路線',
            'src/geo_map.cpp': 'マップの生成', 'src/genworld.cpp': 'マップの生成', 'bin/geodata/places.tsv': 'マップの生成', 'src/geo_map_gui.cpp': '画面',
            'src/fileio.cpp': '不明', 'src/brand_new_thing.cpp': '不明',
        }.items():
            with self.subTest(path):
                self.assertEqual(classify(path), area)


class Select(unittest.TestCase):
    def test_no_change_needs_nothing(self):
        self.assertEqual(select([], merge=True).commands, [])

    def test_docs_only_needs_nothing_until_merge(self):
        self.assertEqual(select(['docs/ai_test.md']).commands, [])
        self.assertEqual(select(['docs/ai_test.md'], merge=True).commands, ['cmake --build build'])

    def test_any_code_runs_every_ctest(self):
        for path in ('src/tests/command.cpp', 'src/town_gui.cpp', 'src/train_cmd.cpp', 'src/fileio.cpp', 'CMakeLists.txt'):
            with self.subTest(path):
                self.assertTrue(has_ctest(select([path])))

    def test_build_settings_rebuild_from_scratch(self):
        self.assertIn('cmake --build build --clean-first', select(['CMakeLists.txt', 'src/town_gui.cpp']).commands)
        self.assertEqual(select(['src/CMakeLists.txt']).build, '通常')

    def test_ai_battles_follow_the_area(self):
        for path, runs in {
            'src/town_gui.cpp': set(), 'src/tests/command.cpp': set(),
            'src/train_cmd.cpp': {'標準'}, 'src/sl/town_sl.cpp': {'標準'},
            'src/economy.cpp': {'標準', '取引先だけ'}, 'src/command.cpp': {'照合つき'},
        }.items():
            with self.subTest(path):
                self.assertEqual(ai_runs(select([path])), runs)

    def test_areas_add_up(self):
        self.assertEqual(ai_runs(select(['src/command.cpp', 'src/train_cmd.cpp'])), {'標準', '照合つき'})

    def test_merge_runs_every_automatic_check(self):
        self.assertEqual(ai_runs(select(['src/town_gui.cpp'], merge=True)), set(AI_RUNS))

    def test_unknown_or_base_file_runs_everything(self):
        for path in ('src/brand_new_thing.cpp', 'src/core/bitmath_func.hpp'):
            with self.subTest(path):
                plan = select(['docs/ai_test.md', path])
                self.assertTrue(plan.full_reasons)
                self.assertEqual(ai_runs(plan), set(AI_RUNS))
                self.assertEqual(plan.screens[:2], [COMMON_SCREENS, MAP_SCREENS])

    def test_screens(self):
        self.assertEqual(select(['src/town_gui.cpp']).screens, ['src/town_gui.cpp のウィンドウのうち、変えたもの'])
        self.assertEqual(select(['src/widget.cpp']).screens, [COMMON_SCREENS])
        self.assertEqual(select(['src/viewport.cpp']).screens, [MAP_SCREENS])
        self.assertEqual(select(['src/view_rotation.cpp']).screens, [MAP_SCREENS, ROTATION])
        self.assertEqual(select(['src/train_cmd.cpp']).screens, [])
        self.assertTrue(select(['src/hotkeys.cpp']).screens)
        self.assertNotIn(COMMON_SCREENS, select(['src/window_type.h']).screens)
        self.assertEqual(len(select([f'src/w{i}_gui.cpp' for i in range(20)]).screens), 1)

    def test_vehicles_the_ai_does_not_drive(self):
        self.assertTrue(any('船' in c for c in select(['src/ship_cmd.cpp']).checks))
        self.assertFalse(any('船や' in c for c in select(['src/train_cmd.cpp']).checks))


class CommandLine(unittest.TestCase):
    def test_reads_commits_renames_and_untracked_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)

            def git(*args):
                subprocess.run(['git', '-C', tmp, '-c', 'user.name=t', '-c', 'user.email=t@example.com', '-c', 'commit.gpgsign=false', *args],
                               check=True, capture_output=True)

            git('init', '-b', 'base')
            (repo / 'src').mkdir()
            (repo / 'src/town_gui.cpp').write_text('a\n' * 20)
            git('add', '.')
            git('commit', '-m', '1')
            git('checkout', '-b', 'work')
            git('mv', 'src/town_gui.cpp', 'src/train_cmd.cpp')
            git('commit', '-m', '2')
            (repo / 'src/economy.cpp').write_text('b\n')
            result = subprocess.run([sys.executable, str(SCRIPT), '--base', 'base'], cwd=repo / 'src', check=True, capture_output=True, text=True)
            for area in ('画面(1件)', '車両と路線(1件)', '物流(1件)'):
                self.assertIn(area, result.stdout)


if __name__ == '__main__':
    unittest.main()
