# 「実際の地図から作る」の同梱データ

[utils/geodata/make_geodata.py](../../utils/geodata/make_geodata.py)(湖と川は [make_water.py](../../utils/geodata/make_water.py)、土地利用は [make_landuse.py](../../utils/geodata/make_landuse.py)、道路と鉄道は [make_transport.py](../../utils/geodata/make_transport.py)、産業は [make_industries.py](../../utils/geodata/make_industries.py))で、次のデータを加工して作ったものです。加工後のデータは、元のデータの作成者が作ったものではありません。

| ファイル | 内容 | 元のデータ |
|---|---|---|
| `japan_towns.tsv` | 日本の市区町村の名前、位置、人口 | 1、3 |
| `places.tsv` | 「場所を選ぶ」に出る地方と都道府県 | 1 |
| `japan_lowland.dat` | 海面より低い陸地(標高だけでは海と区別できない所) | 2、5 |
| `world_towns.tsv` | 日本以外の、人口1万人以上の町 | 4 |
| `rivers.dat` | 川の流れ。日本は長さ5km以上、日本以外は150km以上 | 6 |
| `roads.dat` | 高速道路、国道、主要な地方道。日本以外は粗い形 | 6、8 |
| `railways.dat` | 鉄道の路線。日本以外は粗い形 | 6、8 |
| `industries.tsv` | 発電所、製油所、製鉄所、製紙工場、製材所、鉱山と採石場、工場の位置 | 6 |
| `landuse.dat` | 土地利用(森、農地、市街地)。日本は約120m、世界は約1.2kmの細かさ | 7 |
| `lakes.dat` | 湖と貯水池の形。日本は0.1km²以上、日本以外は30km²以上 | 6 |

## 出典と利用条件

1. アドレス・ベース・レジストリ(デジタル庁)。[公共データ利用規約 第1.0版](https://www.digital.go.jp/resources/open_data/public_data_license_v1.0)。Kurashina Design が [machi-regions](https://github.com/kurashina-design/machi-regions) 1.0.0 で加工したものを、さらに加工しました。
2. 国土数値情報「行政区域データ 2025年版」(国土交通省)。[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)。npm の japan-choropleth 0.1.0 で加工されたものを、さらに加工しました。
3. 市区町村別人口(内閣府「経済・財政と暮らしの指標「見える化」」関連の公開データ、2010年)。出典は総務省「国勢調査」。政令指定都市の区は、市の人口を区の数で割った値です。記録のない所は、町村の種類ごとの仮の値です。
4. [GeoNames](https://www.geonames.org/) の cities1000。[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)。
5. [Terrain Tiles](https://registry.opendata.aws/terrain-tiles/)(Mapzen)。
6. [Overture Maps](https://overturemaps.org/) の base/water、base/infrastructure、base/land_use、transportation/segment、2026-12-16.0。© OpenStreetMap contributors, Overture Maps Foundation。[ODbL 1.0](https://opendatacommons.org/licenses/odbl/1-0/)。**`rivers.dat`、`lakes.dat`、`roads.dat`、`railways.dat`、`industries.tsv` は、ODbL 1.0 で利用できます。** これらを加工したデータベースを配るときも、同じ条件にする必要があります。
7. [ESA WorldCover](https://esa-worldcover.org/) 10 m 2021 v200。© ESA WorldCover project 2021 / Contains modified Copernicus Sentinel data (2021) processed by ESA WorldCover consortium。[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)。
8. [Natural Earth](https://www.naturalearthdata.com/) の 1:10m roads、railroads(日本以外)。パブリックドメイン。

## ゲーム中にダウンロードする標高

標高は同梱していません。ゲームが、選んだ範囲の分だけ Terrain Tiles から読み込み、`geodata_cache` フォルダに保存します。Terrain Tiles の元のデータは次のとおりです([全文](https://github.com/tilezen/joerd/blob/master/docs/attribution.md))。

- ArcticDEM terrain data: DEM(s) were created from DigitalGlobe, Inc., imagery and funded under National Science Foundation awards 1043681, 1559691, and 1542736
- Australia terrain data © Commonwealth of Australia (Geoscience Australia) 2017
- Austria terrain data © offene Daten Österreichs – Digitales Geländemodell (DGM) Österreich
- Canada terrain data contains information licensed under the Open Government Licence – Canada
- Europe terrain data produced using Copernicus data and information funded by the European Union - EU-DEM layers
- Global ETOPO1 terrain data U.S. National Oceanic and Atmospheric Administration
- Mexico terrain data source: INEGI, Continental relief, 2016
- New Zealand terrain data Copyright 2011 Crown copyright (c) Land Information New Zealand and the New Zealand Government
- Norway terrain data © Kartverket
- United Kingdom terrain data © Environment Agency copyright and/or database right 2015
- United States 3DEP (formerly NED) and global GMTED2010 and SRTM terrain data courtesy of the U.S. Geological Survey
