#!/usr/bin/env python3
"""Turn your own Magic Knight Rayearth (USA) dump into what XenonHearth needs.

    python tools/prepare_disc.py "..\\Magic Knight Rayearth (USA)\\Magic Knight Rayearth (USA).cue"

Writes media/disc/ (the disc, in files whose names fit an Xbox 360 package) and gen/ (the game's
program recompiled to C). Both come from your disc: do not upload or share them.
"""
import os, re, subprocess, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def tracks(cue):
    base, out, cur = os.path.dirname(os.path.abspath(cue)), [], None
    for line in open(cue, errors='replace'):
        t = line.strip()
        m = re.match(r'FILE "(.+)"', t)
        if m: cur = os.path.join(base, m.group(1))
        m = re.match(r'TRACK (\d+) (\S+)', t)
        if m: out.append([cur, m.group(2), []])
        m = re.match(r'INDEX (\d+) (\S+)', t)
        if m: out[-1][2].append((m.group(1), m.group(2)))
    return out


def main():
    if len(sys.argv) < 2: sys.exit(__doc__)
    cue = sys.argv[1]
    fh = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(ROOT), 'FireHearth')
    tr = tracks(cue)
    if len({t[0] for t in tr}) != len(tr) or not tr[0][1].startswith('MODE1'):
        sys.exit('Need a Redump-style dump: one .bin per track, data track first.')
    dst = os.path.join(ROOT, 'media', 'disc')
    os.makedirs(dst, exist_ok=True)
    sheet = []
    for n, (path, mode, index) in enumerate(tr, 1):
        if mode == 'AUDIO':
            name, size = 'track%02d.bin' % n, os.path.getsize(path)
            with open(path, 'rb') as i, open(os.path.join(dst, name), 'wb') as o:
                while True:
                    b = i.read(1 << 22)
                    if not b: break
                    o.write(b)
            out_mode = 'AUDIO'
        else:                               # keep the 2048 bytes of user data of each sector
            name, out_mode = 'track%02d.iso' % n, 'MODE1/2048'
            raw = 2352 if mode.endswith('2352') else 2048
            with open(path, 'rb') as i, open(os.path.join(dst, name), 'wb') as o:
                while True:
                    b = i.read(raw * 1024)
                    if not b: break
                    o.write(b if raw == 2048 else b''.join(b[k + 16:k + 2064] for k in range(0, len(b) - raw + 1, raw)))
        sheet += ['FILE "%s" BINARY' % name, '  TRACK %02d %s' % (n, out_mode)] + ['    INDEX %s %s' % x for x in index]
        print('%s: %d MB' % (name, os.path.getsize(os.path.join(dst, name)) >> 20))
    open(os.path.join(dst, 'rayearth.cue'), 'w', newline='\r\n').write('\n'.join(sheet) + '\n')
    subprocess.check_call([sys.executable, os.path.join(HERE, 'xhrecomp.py'), '--firehearth', fh, '--disc', cue,
                           '--out', os.path.join(ROOT, 'gen')])
    subprocess.check_call([sys.executable, os.path.join(HERE, 'xhdsp.py'), os.path.join(dst, 'track01.iso'), os.path.join(ROOT, 'gen')])
    print('Done. Open XenonHearth.sln and build.')


if __name__ == '__main__':
    main()
