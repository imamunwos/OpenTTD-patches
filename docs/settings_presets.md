# 設定プリセット

タイトル画面の「設定プリセット」から、ゲームオプション、AI、NewGRF の設定をまとめて適用できます。
足りない AI（必要なライブラリを含む）と NewGRF は、適用するときにオンラインコンテンツから自動でダウンロードします。

## ファイルの場所

プリセットは 1 件が 1 つの `.cfg` ファイルです。`openttd.cfg` があるフォルダの `preset` フォルダに置くと一覧に出ます。
ゲーム画面の「今の設定を保存」で作ったものもここに入ります。

適用する直前の設定は `_before_apply.cfg` に自動で保存されるので、このプリセットを適用すると 1 回前に戻せます。

## 書き方

`openttd.cfg` と同じ書き方です。書かなかった設定は、適用しても今の値のままです。
一番簡単な作り方は、ゲーム画面で保存してから、要らない行を消すことです。

```ini
[preset]
name = 一覧に出る名前
description = 説明

; ゲームオプション。グループ名と項目名は openttd.cfg と同じ。
[vehicle]
road_side = left

; AI。1 行目はプレイヤー自身の会社の分なので none にする。
[ai_players]
none =
SimpleAI =

; AI のコンテンツ ID。書かないと自動でダウンロードできない。
[ai_content]
SimpleAI = 534d504c

; NewGRF。上から順に読み込む。「=」の後はパラメータで、空なら初期値。
[newgrf]
"595aaa02|JP+ Tracks" =
```

- 名前に空白があるときは、`"LuDiAI AfterFix" =` のように `"` で囲みます。
- コンテンツ ID は <https://bananas.openttd.org/> の各ページの「Content Id」にある 8 桁です。
- NewGRF は `ID|MD5|ファイル名` と書くとその版を探し、手に入らないときは最新版を使います。`ID|名前` と書くと手元の版を使い、なければ最新版をダウンロードします。
- AI の参入数と参入間隔（`[difficulty]` の `max_no_competitors` と `competitors_interval`）、`[ai]` と `[script]` は、画面では「AI」に含まれます。
- ネットワーク、音楽、画面の更新間隔の設定は、書いても無視します。
