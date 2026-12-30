#!/usr/bin/env python3
"""Pack a build into an Xbox Live Arcade package for a modded console or an emulator.

    python tools/make_package.py [--base "path/to/an XBLA package"] [--build build/Release] [--sdk DIR]
    python tools/make_package.py --check package/.../<file>      list and verify any LIVE/PIRS/CON package

Writes package/Content/0000000000000000/584807CC/000D0000/<name>. Copy the Content folder to the root
of the console's hard disk or a USB drive. The package carries no valid Microsoft signature, so an
unmodified console refuses it.

--base is a package you own; only its ESRB_T.PNG rating picture is taken, for the Blades dashboard's
game information page. By default ../ContentBase is searched.
"""
import argparse, glob, hashlib, json, os, struct, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
B, H1, H2, H3 = 0x1000, 0xAA, 0x70E4, 0x4AF768
DATA = 0xB000                                   # where the block area starts
sha = lambda b: hashlib.sha1(b).digest()
le24 = lambda n: struct.pack('<I', n)[:3]


def place(n):
    """Position of data block n in the block area: one hash table per 170 blocks, one per 170 of those, ..."""
    r = n + n // H1 + 1
    if n >= H1: r += n // H2 + 1
    if n >= H2: r += n // H3 + 1
    return r


l0 = lambda n: place(n - n % H1) - 1                    # table with the hash of data block n
l1 = lambda n: place(H1) - 2 if n < H2 else place(n - n % H2) - 2
l2 = lambda n: place(H2) - 3


def header(meta, body, ntable, top, total):
    """All of it but the content id."""
    h = bytearray(DATA)
    h[0:4] = b'LIVE'
    h[0x22C:0x23C] = b'\xff' * 8 + struct.pack('>II', 1, 0)         # licence: any console, full game
    struct.pack_into('>IIIQ', h, 0x340, 0xAD0E, 0x000D0000, 0, body)
    v = meta['version']
    ver = v[0] << 28 | v[1] << 24 | v[2] << 8 | v[3]
    tid = int(meta['title_id'], 16)
    struct.pack_into('>IIIIBBBB', h, 0x354, 0, ver, ver, tid, 0, 0, 1, 1)
    h[0x379:0x379 + 0x24] = b'\x24\x00\x01' + struct.pack('<H', ntable) + le24(0) + top + struct.pack('>II', total, 0)
    wide = lambda o, s, n: h.__setitem__(slice(o, o + n), s.encode('utf-16-be')[:n - 2].ljust(n, b'\0'))
    for k in range(6): wide(0x411 + k * 0x100, meta['display_name'], 0x100); wide(0xD11 + k * 0x100, meta['description'], 0x100)
    wide(0x1611, meta['publisher'], 0x80); wide(0x1691, meta['name'], 0x80)
    h[0x1711] = 0xC0
    icon = open(os.path.join(ROOT, 'title', 'icon.png'), 'rb').read()
    assert len(icon) <= 0x4000
    struct.pack_into('>II', h, 0x1712, len(icon), len(icon))
    h[0x171A:0x171A + len(icon)] = icon; h[0x571A:0x571A + len(icon)] = icon
    return h


def build(files, meta, stamp, out):
    """files: [(name in package, path or bytes)]"""
    dirs, table = {'': 0xFFFF}, []
    for name, _ in files:
        parts = name.split('/')[:-1]
        for i in range(len(parts)):
            d = '/'.join(parts[:i + 1])
            if d not in dirs:
                dirs[d] = len(table)
                table.append([parts[i], dirs['/'.join(parts[:i])], None])
    for name, src in files: table.append([name.split('/')[-1], dirs['/'.join(name.split('/')[:-1])], src])
    size = lambda s: len(s) if isinstance(s, bytes) else os.path.getsize(s)
    ntable = (len(table) * 0x40 + B - 1) // B
    at, listing, chains = ntable, b'', [(0, ntable)]
    for name, parent, src in table:
        n = name.encode('ascii')
        assert len(n) <= 40, name
        if src is None: blocks, length, start, flag = 0, 0, 0, 0x80
        else:
            length = size(src); blocks = (length + B - 1) // B; start, flag = at, 0x40
            chains.append((at, blocks)); at += blocks
        listing += n.ljust(40, b'\0') + bytes([len(n) | flag]) + le24(blocks) + le24(blocks) + le24(start) + struct.pack('>HI', parent, length) + stamp * 2
    total = at
    assert total < H3, 'too large for one package'
    last = {a + n - 1 for a, n in chains if n}

    def blocks():
        listing_ = listing.ljust(ntable * B, b'\0')
        for i in range(ntable): yield listing_[i * B:i * B + B]
        for _, _, src in table:
            if src is None: continue
            if isinstance(src, bytes):
                for i in range(0, len(src), B): yield src[i:i + B].ljust(B, b'\0')
            else:
                with open(src, 'rb') as f:
                    while True:
                        b = f.read(B)
                        if not b: break
                        yield b.ljust(B, b'\0')

    entry = lambda h, status, nxt: h + struct.pack('>I', status << 24 | nxt)
    end = lambda t: bytes(t).ljust(0xFF0, b'\0') + struct.pack('>I', total) + b'\0' * 12
    tmp = out + '.part'
    with open(tmp, 'w+b') as f:
        def put(pos, b): f.seek(DATA + pos * B); f.write(b)
        t0, t1, t2, n = bytearray(), bytearray(), bytearray(), 0
        for b in blocks():
            put(place(n), b)
            t0 += entry(sha(b), 0x80, 0xFFFFFF if n in last else n + 1)
            n += 1
            if n % H1 == 0 or n == total:
                e = end(t0); put(l0(n - 1), e); top = sha(e); t0 = bytearray(); t1 += entry(top, 0, 0)
                if total > H1 and (n % H2 == 0 or n == total):
                    e = end(t1); put(l1(n - 1), e); top = sha(e); t1 = bytearray(); t2 += entry(top, 0, 0)
        if total > H2: e = end(t2); put(l2(0), e); top = sha(e)
        assert n == total
        f.seek(0, 2); body = f.tell() - DATA

        h = header(meta, body, ntable, top, total)
        cid = sha(bytes(h[0x344:DATA])); h[0x32C:0x340] = cid
        f.seek(0); f.write(h)
    return tmp, cid.hex().upper() + '58'


class Package:
    def __init__(s, path):
        s.f = open(path, 'rb'); s.h = s.f.read(DATA)
        assert s.h[:4] in (b'LIVE', b'PIRS', b'CON '), 'not a package'
        d = s.h[0x379:0x39D]
        s.shift, s.top, s.total = 0 if d[2] & 1 else 1, d[8:28], struct.unpack('>I', d[28:32])[0]
        assert s.shift == 0, 'only read-only packages (Live Arcade, downloads) are understood'
        raw = b''.join(s.block(i) for i in range(struct.unpack('<H', d[3:5])[0]))
        ent = [raw[i:i + 64] for i in range(0, len(raw), 64) if raw[i + 40] & 0x3F]
        def full(e):
            p, n = struct.unpack('>H', e[50:52])[0], e[:e[40] & 0x3F].decode('ascii')
            return n if p == 0xFFFF else full(ent[p]) + '/' + n
        s.files = {full(e): (int.from_bytes(e[47:50], 'little'), struct.unpack('>I', e[52:56])[0]) for e in ent if not e[40] & 0x80}

    def at(s, pos): s.f.seek(DATA + pos * B); return s.f.read(B)
    def block(s, n): return s.at(place(n))
    def read(s, name):
        n, size = s.files[name]; out = []
        for _ in range((size + B - 1) // B):
            out.append(s.block(n)); n = int.from_bytes(s.at(l0(n))[n % H1 * 24 + 21:n % H1 * 24 + 24], 'big')
        return b''.join(out)[:size]

    def verify(s):
        """Every hash, from the content id down."""
        bad = []
        if sha(s.h[0x344:DATA]) != s.h[0x32C:0x340]: bad.append('header')
        top = s.at(l2(0)) if s.total > H2 else s.at(l1(0)) if s.total > H1 else s.at(l0(0))
        if sha(top) != s.top: bad.append('top table')
        for g in range(0, s.total, H2):
            m = s.at(l1(g)) if s.total > H1 else None
            if s.total > H2 and sha(m) != top[g // H2 * 24:][:20]: bad.append('table %d' % g)
            for a in range(g, min(g + H2, s.total), H1):
                t = s.at(l0(a))
                if m and sha(t) != m[(a - g) // H1 * 24:][:20]: bad.append('hashes of %d' % a)
                for n in range(a, min(a + H1, s.total)):
                    if sha(s.block(n)) != t[(n - a) * 24:][:20]: bad.append('block %d' % n)
        return bad


def options(p):
    p.add_argument('--base')
    p.add_argument('--build', default=os.path.join(ROOT, 'build', 'Release'))
    p.add_argument('--sdk', default=os.environ.get('RXDK360', r'C:\Program Files\RXDK-360'))


def collect(a, xex):
    """Title facts, the files of the package and their date. Writes the retail flavour of the executable, which the console runs, to xex."""
    meta = json.load(open(os.path.join(ROOT, 'title', 'title.json'), encoding='utf-8'))
    T = lambda n: os.path.join(ROOT, 'title', n)
    dev = os.path.join(a.build, 'default.xex')
    if not os.path.exists(dev): sys.exit('no %s: build the project first' % dev)
    tool = os.path.join(a.sdk, 'bin', 'clang', 'bin', 'XexTool.exe')
    subprocess.run([tool, '-m', 'r', '-r', 'a', '-o', xex, dev], stdout=subprocess.DEVNULL)
    if not os.path.exists(xex) or os.path.getmtime(xex) < os.path.getmtime(dev): sys.exit('XexTool failed: ' + tool)
    t = time.gmtime(os.path.getmtime(dev))      # the build's date, so that packing a build again gives the same file
    stamp = struct.pack('>HH', (t.tm_year - 1980) << 9 | t.tm_mon << 5 | t.tm_mday, t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec // 2)

    rating = meta['rating']['image']
    files = [('default.xex', xex), ('ArcadeInfo.xml', T('ArcadeInfo.xml')), ('icon.png', T('icon.png'))]
    files += [(x['icon'] + '.png', T(x['icon'] + '.png')) for x in meta['achievements']]
    bases = [a.base] if a.base else sorted(glob.glob(os.path.join(ROOT, '..', 'ContentBase', '*', '000D0000', '*')))
    for b in bases:
        k = Package(b)
        if rating in k.files: files.append((rating, k.read(rating))); print('%s from %s' % (rating, os.path.basename(b))); break
    else: print('warning: no package with %s given: the Blades information page will have no rating picture' % rating)
    files += [('media/' + n, os.path.join(ROOT, 'media', n)) for n in ('border.jpg', 'logo.png')]
    files += [('disc/' + n, os.path.join(ROOT, 'media', 'disc', n)) for n in ('rayearth.cue', 'track01.iso', 'track02.bin')]
    return meta, files, stamp


def main():
    p = argparse.ArgumentParser()
    options(p); p.add_argument('--check')
    p.add_argument('--out', default=os.path.join(ROOT, 'package'))
    a = p.parse_args()
    if a.check:
        k = Package(a.check)
        for n, (_, size) in k.files.items(): print('%11d  %s' % (size, n))
        bad = k.verify()
        print('%d blocks, %s' % (k.total, 'all hashes right' if not bad else '%d WRONG: %s' % (len(bad), bad[:5])))
        sys.exit(bool(bad))
    os.makedirs(a.out, exist_ok=True)
    meta, files, stamp = collect(a, os.path.join(a.out, 'default.xex'))
    d = os.path.join(a.out, 'Content', '0' * 16, meta['title_id'], '000D0000')
    os.makedirs(d, exist_ok=True)
    tmp, name = build(files, meta, stamp, os.path.join(d, 'new'))
    for old in glob.glob(os.path.join(d, '*')):
        if not old.endswith('.part'): os.remove(old)
    os.replace(tmp, os.path.join(d, name))
    print(os.path.join(d, name), '%.0f MB' % (os.path.getsize(os.path.join(d, name)) / 1e6))


if __name__ == '__main__': main()
