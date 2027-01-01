#!/usr/bin/env python3
"""make_water.py の入力を、Overture Maps の公開データ(Amazon S3)から取り出す。

使い方: fetch_water.py japan|world 出力.parquet [--release 2026-12-16.0]
japan は日本の周りの川、湖、貯水池のすべて(約270MB)、world は世界の名前のある川と大きな湖(約3.3GB)。
"""

import argparse

import pyarrow.dataset as ds
import pyarrow.fs as fs
import pyarrow.parquet as pq


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('area', choices=['japan', 'world'])
    parser.add_argument('out')
    parser.add_argument('--release', default='2026-12-16.0')
    args = parser.parse_args()

    s3 = fs.S3FileSystem(anonymous=True, region='us-west-2')
    data = ds.dataset(f'overturemaps-us-west-2/release/{args.release}/theme=base/type=water/', filesystem=s3, format='parquet')
    name = ds.field('names', 'primary')
    x0, x1, y0, y1 = (ds.field('bbox', k) for k in ('xmin', 'xmax', 'ymin', 'ymax'))
    water = ds.field('subtype').isin(['lake', 'reservoir'])
    rivers = (ds.field('class') == 'river') & name.is_valid()
    if args.area == 'japan':
        wanted = (rivers | water) & (x0 < 146) & (x1 > 122.5) & (y0 < 45.7) & (y1 > 24)
    else:
        wanted = rivers | (water & ((x1 - x0) * (y1 - y0) > 0.0008))

    columns = {'n': name, 'geometry': ds.field('geometry'), 'subtype': ds.field('subtype'), 'class': ds.field('class')}
    writer = None
    count = 0
    for batch in data.to_batches(columns=columns, filter=wanted, batch_size=32768, batch_readahead=4, fragment_readahead=2):
        if batch.num_rows == 0:
            continue
        writer = writer or pq.ParquetWriter(args.out, batch.schema, compression='zstd')
        writer.write_batch(batch)
        count += batch.num_rows
    writer.close()
    print(f'{count} 件')


if __name__ == '__main__':
    main()
