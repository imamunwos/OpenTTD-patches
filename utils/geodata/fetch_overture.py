#!/usr/bin/env python3
"""make_transport.py と make_industries.py の入力を、Overture Maps の公開データ(Amazon S3)から取り出す。

使い方: fetch_overture.py transport|plants|industrial 出力.parquet [--release 2026-12-16.0]
transport は日本の周りの主な道路と鉄道、plants は世界の発電所、industrial は世界の工業用地、工場、採石場。
"""

import argparse

import pyarrow.dataset as ds
import pyarrow.fs as fs
import pyarrow.parquet as pq

F = ds.field
COMMON = {'n': F('names', 'primary'), 'subtype': F('subtype'), 'class': F('class')}
AREA = (F('bbox', 'xmin') < 146) & (F('bbox', 'xmax') > 122.5) & (F('bbox', 'ymin') < 45.7) & (F('bbox', 'ymax') > 24)
# 名前: (場所, 取り出すもの, 列)
SOURCES = {
    'transport': ('theme=transportation/type=segment',
                  AREA & ((F('subtype') == 'rail') | F('class').isin(['motorway', 'trunk', 'primary'])),
                  {'subclass': F('subclass'), 'rail_flags': F('rail_flags'), 'geometry': F('geometry')}),
    'plants': ('theme=base/type=infrastructure', F('class') == 'plant', {'bbox': F('bbox'), 'tags': F('source_tags')}),
    'industrial': ('theme=base/type=land_use', F('class').isin(['industrial', 'works', 'quarry']),
                   {'bbox': F('bbox'), 'tags': F('source_tags')}),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('source', choices=SOURCES)
    parser.add_argument('out')
    parser.add_argument('--release', default='2026-12-16.0')
    args = parser.parse_args()

    place, wanted, columns = SOURCES[args.source]
    s3 = fs.S3FileSystem(anonymous=True, region='us-west-2')
    data = ds.dataset(f'overturemaps-us-west-2/release/{args.release}/{place}/', filesystem=s3, format='parquet')
    writer = None
    count = 0
    for batch in data.to_batches(columns=COMMON | columns, filter=wanted, batch_size=32768, batch_readahead=4, fragment_readahead=4):
        if batch.num_rows == 0:
            continue
        writer = writer or pq.ParquetWriter(args.out, batch.schema, compression='zstd')
        writer.write_batch(batch)
        count += batch.num_rows
    writer.close()
    print(f'{count} 件')


if __name__ == '__main__':
    main()
