#!/usr/bin/env python3
"""Build title/XenonHearth.spa (achievements, strings, pictures: the XEX's title section) and
title/ArcadeInfo.xml (what the Arcade area of the Blades dashboard shows) from title/title.json.
The layout follows a retail Xbox Live Arcade title's."""
import json, os, struct
from xml.sax.saxutils import escape, quoteattr

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
T = os.path.join(ROOT, 'title')
t = json.load(open(os.path.join(T, 'title.json')))
tid = int(t['title_id'], 16)
ach = t['achievements']
assert len(ach) == 12 and sum(a['g'] for a in ach) == 200, 'an Arcade title has 12 achievements worth 200'

strings = {0x8000: t['name'], 0x7F00: 'Game Type', 0x7F01: 'Ranked Match', 0x7F02: 'Player Match'}
for a in ach:
    for k, key in enumerate(('name', 'done', 'how')): strings[a['id'] * 3 + k] = a[key]


# The size counts everything after the tag. (Emulators ignore it; the console then finds no strings.)
def sect(tag, body): return tag + struct.pack('>II', 1, len(body) + 8) + body


xach = struct.pack('>H', 12) + b''.join(
    struct.pack('>HHHHIHHI16x', a['id'], a['id'] * 3, a['id'] * 3 + 1, a['id'] * 3 + 2, a['id'], a['g'], 0, 9) for a in ach)
xthd = b'XTHD' + struct.pack('>IIII4H16x', 1, 0, tid, 3, *t['version'])
xcxt = struct.pack('>I', 1) + struct.pack('>IHHII', 0x800A, 0, 0x7F00, 1, 0)
xitb = struct.pack('>I', 13)
images = {0x8000: 'icon.png'}
images.update({a['id']: a['icon'] + '.png' for a in ach})
for i in sorted(images, reverse=True): xitb += struct.pack('>II', i, len(images[i])) + images[i].encode()
xstr = struct.pack('>H', len(strings))
for i in strings:
    b = strings[i].encode('utf-8')
    xstr += struct.pack('>HH', i, len(b)) + b

tag = lambda s: int.from_bytes(s, 'big')
entries = [((1, tag(b'XACH')), sect(b'XACH', xach)), ((1, tag(b'XCXT')), sect(b'XCXT', xcxt)), ((1, tag(b'XITB')), sect(b'XITB', xitb)),
           ((1, tag(b'XPRP')), sect(b'XPRP', struct.pack('>H', 0))), ((1, tag(b'XSTC')), sect(b'XSTC', struct.pack('>I', 1))),
           ((1, tag(b'XTHD')), xthd)]
entries += [((2, i), open(os.path.join(T, images[i]), 'rb').read()) for i in sorted(images)]
entries += [((3, 1), sect(b'XSTR', xstr))]
entries.sort(key=lambda e: e[0])
data, table = b'', b''
for (ns, i), b in entries:
    table += struct.pack('>HQII', ns, i, len(data), len(b))
    data += b
FREE = 16
spa = b'XDBF' + struct.pack('>5I', 0x10000, len(entries), len(entries), FREE, 1) + table + struct.pack('>I', len(data)).ljust(FREE * 8, b'\0') + data
open(os.path.join(T, 'XenonHearth.spa'), 'wb').write(spa)

r = t['rating']
x = ['<ArcadeInfo>',
     '  <TitleInfo ID="%d" Name=%s Path="default.xex" ImagePath="icon.png" MaxCred="200" MinPlayers="1" MaxPlayers="1" ScoreName="High Score">' % (tid, quoteattr(t['name'])),
     '    <Description>%s</Description>' % escape(t['description'])]
x += ['    <Genre genreId="%s" />' % g for g in t['genres']]
x += ['    <AchievementInfo ID="%d" ImagePath="%s.png"/>' % (a['id'], a['icon']) for a in ach]
x += ['    <Parental-Control>', '      <System id="%s" ImagePath="%s">%s</System>' % (r['system'], r['image'], escape(r['text'])), '    </Parental-Control>',
      '  </TitleInfo>', '</ArcadeInfo>', '']
# Unicode big-endian with a byte order mark, as the dashboard expects
open(os.path.join(T, 'ArcadeInfo.xml'), 'wb').write(b'\xfe\xff' + '\r\n'.join(x).encode('utf-16-be'))
open(os.path.join(T, 'xex.xml'), 'w', newline='\r\n').write(
    '<?xml version="1.0"?>\n<xex>\n  <titleid id="0x%08X"/>\n</xex>\n' % tid)
print('XenonHearth.spa: %d bytes, %d achievements; ArcadeInfo.xml written' % (len(spa), len(ach)))
