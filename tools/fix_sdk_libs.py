#!/usr/bin/env python3
"""Work around two link libraries that some RXDK-360 installs get wrong.

The clang toolset links lib/xbox/kernel_import.a (kernel and XAM import thunks) and
lib/xbox/libcompat.a (small runtime helpers). On an affected install the first holds 32-bit ELF
objects while the compiler makes 64-bit ones ("kernel_import.o is incompatible with ..."), and the
second is missing. This makes good copies in lib/ of this project; the SDK is not touched.

    python tools/fix_sdk_libs.py ["C:\\Program Files\\RXDK-360"]
"""
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def members(path):
    b = open(path, 'rb').read()
    long_names, p = b'', 8
    while p + 60 <= len(b):
        h, n = b[p:p + 60], int(b[p + 48:p + 58])
        name, data = h[:16].strip().decode(), b[p + 60:p + 60 + n]
        if name == '//': long_names = data
        elif name not in ('/', '/SYM64/'):
            if name[0] == '/' and name[1:].isdigit(): name = long_names[int(name[1:]):].split(b'\n')[0].decode()
            yield name.rstrip('/'), data
        p += 60 + n + (n & 1)


def import_source(m):
    """Assembler source for the import thunks and records of an ELF32 object."""
    be = lambda o, n: int.from_bytes(m[o:o + n], 'big')
    so, n, st = be(32, 4), be(48, 2), be(50, 2)
    sec = [[be(so + 40 * i + 4 * k, 4) for k in range(10)] for i in range(n)]
    cs = lambda o: m[o:m.index(0, o)].decode()
    names = [cs(sec[st][4] + s[0]) for s in sec]
    thunks = {x[9:] for x in names if x.startswith('.kthunks.')}
    out = []
    for x, s in zip(names, sec):
        if x.startswith('.kthunks.'): sym, labels, flags = x[9:], [x[9:]], 'axG'
        elif x.startswith('.kvars.'):
            sym, labels, flags = x[7:], ['__imp_' + x[7:]], 'awG'
            if sym not in thunks: labels.append(sym)        # a variable: no code thunk
        else: continue
        words = ', '.join('0x%08X' % be(s[4] + i, 4) for i in range(0, s[5], 4))
        out.append('.section %s,"%s",@progbits,%s,comdat\n.balign 4\n%s.long %s\n'
                   % (x, flags, sym, ''.join('.globl %s\n%s:\n' % (l, l) for l in labels), words))
    return ''.join(out), len(out)


def main():
    sdk = sys.argv[1] if len(sys.argv) > 1 else os.environ.get('RXDK360', r'C:\Program Files\RXDK-360')
    lib, clang, dst = os.path.join(sdk, 'lib', 'xbox'), os.path.join(sdk, 'bin', 'clang', 'bin'), os.path.join(ROOT, 'lib')
    os.makedirs(dst, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        def archive(name, files):
            out = os.path.join(dst, name)
            if os.path.exists(out): os.remove(out)
            subprocess.check_call([os.path.join(clang, 'llvm-ar.exe'), 'rcs', out] + files)
            print('lib/' + name)

        name, obj = next(members(os.path.join(lib, 'kernel_import.a')))
        o = os.path.join(tmp, 'kernel_import.o')
        if obj[4] == 1:
            src, n = import_source(obj)
            s = os.path.join(tmp, 'kernel_import.s')
            open(s, 'w', newline='\n').write(src)
            subprocess.check_call([os.path.join(clang, 'clang.exe'), '--target=powerpc64-unknown-xbox360', '-c', s, '-o', o])
            print('kernel_import.a: %d records converted from 32-bit ELF' % n)
        else:
            open(o, 'wb').write(obj)
            print('kernel_import.a: this SDK\'s copy is fine')
        archive('kernel_import.a', [o])
        # register save/restore, stack probe and integer conversion helpers the XDK libraries call
        files = []
        for name, data in members(os.path.join(lib, 'libcMT.a')):
            if os.path.basename(name) in ('chkstk.o', 'crtfpr.o', 'crtgpr.o', 'crtvmx.o', 'u64tod.o'):
                files.append(os.path.join(tmp, os.path.basename(name)))
                open(files[-1], 'wb').write(data)
        assert len(files) == 5, 'helpers not found in libcMT.a'
        archive('rthelpers.a', files)


main()
