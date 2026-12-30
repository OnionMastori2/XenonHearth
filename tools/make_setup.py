#!/usr/bin/env python3
"""Build the installer for players.

    python tools/make_setup.py [--base "path/to/an XBLA package"] [--build build/Release] [--sdk DIR]

Build the project first. Writes dist/XenonHearth Setup.exe and, with a README and the licences,
dist/XenonHearth-<version>.zip. Uses the C# compiler that comes with Windows. Elsewhere it needs Mono's
mcs and --framework, a folder with Microsoft's .NET Framework 4.5 reference assemblies (NuGet:
Microsoft.NETFramework.ReferenceAssemblies.net45): Mono's own have calls that Windows lacks.

The installer holds the retail executable, artwork and package header; nothing from media/disc goes
in. Players give it their own disc, and it makes the same package as tools/make_package.py.
"""
import argparse, gzip, hashlib, io, json, os, shutil, struct, subprocess, sys, tempfile, zipfile
import make_package as mp

ROOT = mp.ROOT
REPO = 'https://github.com/OnionMastori2/XenonHearth'
MANIFEST = b'''<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
<assemblyIdentity version="1.0.0.0" name="XenonHearth.Setup"/>
<trustInfo xmlns="urn:schemas-microsoft-com:asm.v3"><security><requestedPrivileges><requestedExecutionLevel level="asInvoker" uiAccess="false"/></requestedPrivileges></security></trustInfo>
<application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings>
<dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true</dpiAware>
<longPathAware xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">true</longPathAware>
</windowsSettings></application>
<compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1"><application><supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/></application></compatibility>
</assembly>'''


def sha1(path):
    h = hashlib.sha1()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest().upper()


def resources(png):
    """A .res file with the icon and the manifest."""
    def item(kind, name, data):
        head = struct.pack('<HHHHIHHII', 0xFFFF, kind, 0xFFFF, name, 0, 0x1030, 0x409, 0, 0)
        r = struct.pack('<II', len(data), len(head) + 8) + head + data
        return r + b'\0' * (-len(r) % 4)
    w, h = struct.unpack('>II', png[16:24])
    group = struct.pack('<HHH', 0, 1, 1) + struct.pack('<BBBBHHIH', w & 255, h & 255, 0, 0, 1, 32, len(png), 1)
    empty = struct.pack('<IIHHHHIHHII', 0, 32, 0xFFFF, 0, 0xFFFF, 0, 0, 0, 0, 0, 0)
    return empty + item(3, 1, png) + item(14, 32512, group) + item(24, 1, MANIFEST)


def compiler():
    w = os.environ.get('WINDIR', '')
    for f in ('Framework64', 'Framework'):
        c = os.path.join(w, 'Microsoft.NET', f, 'v4.0.30319', 'csc.exe')
        if w and os.path.exists(c): return c
    return shutil.which('mcs') or sys.exit('No C# compiler: neither .NET Framework 4 nor Mono was found.')


def main():
    p = argparse.ArgumentParser()
    mp.options(p); p.add_argument('--framework'); p.add_argument('--out', default=os.path.join(ROOT, 'dist'))
    a = p.parse_args()
    cc = compiler()
    if not cc.endswith('csc.exe') and not a.framework: sys.exit('--framework is needed with ' + cc)
    lib = lambda n: '/r:' + os.path.join(a.framework or '', n + '.dll')
    refs = [lib('System.Drawing'), lib('System.Windows.Forms')]
    if a.framework: refs += ['/nostdlib+', '/noconfig', lib('mscorlib'), lib('System'), lib('System.Core')]
    os.makedirs(a.out, exist_ok=True)
    tmp = tempfile.mkdtemp()
    try:
        meta, files, stamp = mp.collect(a, os.path.join(tmp, 'default.xex'))
        disc = os.path.join(ROOT, 'media', 'disc')
        data, audio = os.path.join(disc, 'track01.iso'), os.path.join(disc, 'track02.bin')
        keep = [(n, s if isinstance(s, bytes) else open(s, 'rb').read()) for n, s in files if s not in (data, audio)]
        assert not any(n.startswith('disc/') and n != 'disc/rayearth.cue' for n, _ in keep)
        head = mp.header(meta, 0, 0, b'\0' * 20, 0)

        z = io.BytesIO()
        z.write(stamp + struct.pack('<I', len(head)) + head + struct.pack('<I', len(keep)))
        for n, b in keep: z.write(bytes([len(n)]) + n.encode('ascii') + struct.pack('<I', len(b)) + b)
        version = '.'.join(map(str, meta['version'][:2]))
        need = os.path.getsize(data) + os.path.getsize(audio) + sum(len(b) for _, b in keep) + (24 << 20)
        with open(data, 'rb') as f: product = f.read(48)[32:].decode('ascii')
        info = dict(version=version, folder=meta['name'], title_id=meta['title_id'], repo=REPO, product=product, need=need,
                    data_size=os.path.getsize(data), data_sha1=sha1(data), audio_size=os.path.getsize(audio), audio_sha1=sha1(audio))
        icon = open(os.path.join(ROOT, 'title', 'icon.png'), 'rb').read()
        put = {'info': '\n'.join('%s=%s' % x for x in info.items()).encode(), 'payload': gzip.compress(z.getvalue(), 9, mtime=0), 'win.res': resources(icon)}
        for n, b in put.items(): open(os.path.join(tmp, n), 'wb').write(b)
        S = lambda n: os.path.join(ROOT, 'setup', n)
        exe = os.path.join(a.out, 'XenonHearth Setup.exe')
        res = [(os.path.join(tmp, 'info'), 'info'), (os.path.join(tmp, 'payload'), 'payload'), (S('side.jpg'), 'side'), (os.path.join(ROOT, 'media', 'logo.png'), 'logo')]
        subprocess.check_call([cc, '/nologo', '/target:winexe', '/platform:x64', '/optimize+', '/codepage:65001', '/langversion:5', '/out:' + exe,
                               '/win32res:' + os.path.join(tmp, 'win.res')] + refs
                              + ['/resource:%s,%s' % r for r in res] + [S('Install.cs'), S('Window.cs')])
    finally: shutil.rmtree(tmp, ignore_errors=True)
    out = os.path.join(a.out, 'XenonHearth-%s.zip' % version)
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as f:
        f.write(exe, os.path.basename(exe))
        f.writestr('README.txt', open(S('README.txt'), encoding='utf-8').read().replace('{version}', version).replace('\n', '\r\n'))
        f.write(os.path.join(ROOT, 'LICENSE'), 'LICENSE.txt')
    print(exe, '%.1f MB' % (os.path.getsize(exe) / 1e6)); print(out)


if __name__ == '__main__': main()
