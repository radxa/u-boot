#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0+
"""Pack external OS device trees into a FIT indexed by board compatible."""

import argparse
import gzip
from pathlib import Path
import re
import subprocess
import tempfile


def build(args, tmp):
    """Give each board exactly one configuration, with no implicit default."""
    images = []
    configs = {}
    for i, dtb in enumerate(args.dtb):
        properties = subprocess.check_output(
            ['fdtget', '-t', 's', dtb, '/', 'compatible'], text=True
        ).split()
        if not properties:
            raise ValueError(f'{dtb}: missing root compatible')
        compat = properties[0]
        if not re.fullmatch(r'[a-zA-Z0-9,._+-]+', compat):
            raise ValueError(f'{dtb}: invalid compatible {compat!r}')
        if compat in configs:
            raise ValueError(f'{dtb}: duplicate compatible {compat}')
        data = dtb.read_bytes()
        if len(data) > 2 * 1024 * 1024:
            raise ValueError(f'{dtb}: exceeds 2 MiB')
        # gzip.compress(..., mtime=0) may inherit zlib's host OS byte.
        with (tmp / f'{i}.gz').open('wb') as output:
            with gzip.GzipFile(filename='', mode='wb', fileobj=output,
                               compresslevel=9, mtime=0) as stream:
                stream.write(data)
        images.append(f"""
        fdt-{i} {{
            description = "{compat}";
            data = /incbin/("{i}.gz");
            type = "flat_dt";
            arch = "arm64";
            compression = "gzip";
            hash-1 {{ algo = "sha256"; }};
        }};""")
        configs[compat] = f"""
        {compat} {{
            description = "{compat}";
            fdt = "fdt-{i}";
        }};"""

    its = tmp / 'os-dtbs.its'
    its.write_text(f"""/dts-v1/;
/ {{
    description = "OS device trees";
    #address-cells = <1>;
    images {{ {''.join(images)}
    }};
    configurations {{ {''.join(configs.values())}
    }};
}};
""")
    subprocess.run([args.mkimage, '-f', its, args.output], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mkimage', default='mkimage')
    parser.add_argument('-o', '--output', required=True, type=Path)
    parser.add_argument('dtb', nargs='+', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        try:
            build(args, Path(tmp))
        except (OSError, ValueError, subprocess.CalledProcessError) as exc:
            parser.error(str(exc))


if __name__ == '__main__':
    main()
