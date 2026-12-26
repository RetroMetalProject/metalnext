#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Crespo Tascón
"""The release's files, after ./build.sh: its zip (every Raspberry Pi model's files in it), as release.txt lists it,
and SHA256SUMS, into out/release/.

    python3 release.py

release.txt says what goes into each zip: a kernel or the armstub from out/, a small text file from card/, one of
the Raspberry Pi firmware's files, downloaded from github.com/raspberrypi/firmware at the revision it names, or a file
by its full address (the Wi-Fi chips' firmware), each checked against its SHA-256. The launcher's release has a second
zip, `card`: a whole starter card. The zips are made the same way every time (sorted names, a fixed date, deflate at
level 9), so the files inside them are the same bytes as the zips the catalog offers.
"""
import hashlib
import os
import sys
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.abspath(__file__))
ZIP_TIME = (1980, 1, 1, 0, 0, 0)


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def firmware(rev, name, want):
    """A firmware file from raspberrypi/firmware's boot/ at `rev`, downloaded once into build/firmware/<rev>/."""
    path = os.path.join(ROOT, 'build', 'firmware', rev, name)
    if not os.path.isfile(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        url = f'https://github.com/raspberrypi/firmware/raw/{rev}/boot/{name}'
        print(f'downloading {name}')
        with urllib.request.urlopen(url, timeout=60) as r:
            data = r.read()
        with open(path + '.part', 'wb') as f:
            f.write(data)
        os.replace(path + '.part', path)
    data = open(path, 'rb').read()
    if sha256(data) != want:
        sys.exit(f'{name}: SHA-256 {sha256(data)}, release.txt says {want}')
    return data


def download(url, want):
    """A file by its address (the Wi-Fi chips' firmware, for the starter card), downloaded once into build/download/,
    kept by its SHA-256 and checked against it."""
    path = os.path.join(ROOT, 'build', 'download', want)
    if not os.path.isfile(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        print(f'downloading {url.rsplit("/", 1)[-1]}')
        with urllib.request.urlopen(url, timeout=60) as r:
            data = r.read()
        with open(path + '.part', 'wb') as f:
            f.write(data)
        os.replace(path + '.part', path)
    data = open(path, 'rb').read()
    if sha256(data) != want:
        sys.exit(f'{url}: SHA-256 {sha256(data)}, release.txt says {want}')
    return data


def main():
    rev, zips, current = None, [], None
    for n, line in enumerate(open(os.path.join(ROOT, 'release.txt')), 1):
        words = line.split()
        if not words or words[0].startswith('#'):
            continue
        if words[0] == 'firmware' and len(words) == 2:
            rev = words[1]
        elif words[0] == 'zip' and len(words) in (2, 3):     # zip <name> [pi3,pi4,pi5 | card]
            current = (words[1], [])
            zips.append(current)
        elif words[0] == 'file' and len(words) in (3, 4) and current is not None:
            current[1].append(words[1:])
        elif words[0] in ('id', 'version', 'build', 'tag', 'channel', 'licence', 'source', 'keep'):
            pass                                    # for the catalog (tools/catalog fetch)
        else:
            sys.exit(f'release.txt, line {n}: {line.strip()}')
    out = os.path.join(ROOT, 'out', 'release')
    os.makedirs(out, exist_ok=True)
    sums = []
    for name, files in zips:
        contents = {}
        for entry in files:
            dest, source = entry[0], entry[1]
            if source.startswith('https://'):
                if len(entry) != 3:
                    sys.exit(f'{dest}: a downloaded file needs its SHA-256')
                contents[dest] = download(source, entry[2])
            elif source.startswith('firmware/'):
                if rev is None or len(entry) != 3:
                    sys.exit(f'{dest}: a firmware file needs the firmware revision and its SHA-256')
                contents[dest] = firmware(rev, source[len('firmware/'):], entry[2])
            else:
                data = open(os.path.join(ROOT, source), 'rb').read()
                if len(entry) == 3 and sha256(data) != entry[2]:
                    sys.exit(f'{source}: SHA-256 {sha256(data)}, release.txt says {entry[2]}')
                contents[dest] = data
        path = os.path.join(out, name)
        with zipfile.ZipFile(path, 'w') as z:
            for dest in sorted(contents):
                info = zipfile.ZipInfo(dest, ZIP_TIME)
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = 0o644 << 16
                z.writestr(info, contents[dest], compresslevel=9)
        sums.append(f'{sha256(open(path, "rb").read())}  {name}\n')
        print(f'{path}: {len(contents)} files')
    with open(os.path.join(out, 'SHA256SUMS'), 'w') as f:
        f.writelines(sums)
    print(''.join(sums), end='')


if __name__ == '__main__':
    main()
