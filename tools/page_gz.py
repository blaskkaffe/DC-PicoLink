#!/usr/bin/env python3
"""The web page out of esp32/main/web.c (the C string PAGE), or any file, gzipped for the firmware.
   page_gz.py page <web.c> <out.gz>      page_gz.py file <in> <out.gz>      page_gz.py html <web.c> <out.html>
The C string is read here, not by a compiler: ESP-IDF's build has none for the PC. tools/check-web-page.sh
compares the two."""
import gzip, re, sys

def page(path):
    s = open(path, encoding='utf-8').read()
    names = dict(re.findall(r'^#define (N_\w+)\s+"([^"\\]*)"', s, re.M))
    i = s.index('PAGE[] =') + 8
    out = []
    tok = re.compile(r'\s+|/\*.*?\*/|"((?:[^"\\\n]|\\.)*)"|(\w+)|(;)', re.S)
    esc = {'n': '\n', 't': '\t', 'r': '\r', '"': '"', '\\': '\\', "'": "'"}
    while True:
        m = tok.match(s, i)
        if not m: sys.exit(f'{path}: not a part of a string at line {s.count(chr(10), 0, i) + 1}')
        i = m.end()
        if m.group(3): break
        if m.group(2): out.append(names[m.group(2)])
        elif m.group(1) is not None: out.append(re.sub(r'\\(?:u([0-9a-fA-F]{4})|(.))', lambda e: chr(int(e.group(1), 16)) if e.group(1) else esc[e.group(2)], m.group(1)))
    return ''.join(out).encode()

if __name__ == '__main__':
    what, src, dst = sys.argv[1:4]
    data = open(src, 'rb').read() if what == 'file' else page(src)
    out = data if what == 'html' else gzip.compress(data, 9, mtime=0)
    try: same = open(dst, 'rb').read() == out
    except OSError: same = False
    if not same: open(dst, 'wb').write(out)
