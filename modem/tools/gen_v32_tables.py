#!/usr/bin/env python3
"""Regenerates lib/v32bis_tables.h from a spandsp checkout (coordinate data only).
usage: gen_v32_tables.py /path/to/spandsp/src/v17_v32bis_tx_constellation_maps.h > lib/v32bis_tables.h"""
import re, sys
src = open(sys.argv[1]).read()
print('/* V.32bis / V.17 signal-space coordinates (ITU-T V.32bis Figs 2-5, V.17). Generated. */')
print('#ifndef DCM_V32BIS_TABLES_H\n#define DCM_V32BIS_TABLES_H\ntypedef struct { signed char re, im; } v32_point_t;')
for name, n in [('14400', 128), ('12000', 64), ('9600', 32), ('7200', 16), ('4800', 4), ('abcd', 4)]:
    m = re.search(r'v17_v32bis_%s_constellation\[%d\] =\n#endif\n\{(.*?)\};' % (name, n), src, re.S)
    pts = re.findall(r'SCALE\(\s*(-?[0-9.]+)f\),\s*FP_CONSTELLATION_SCALE\(\s*(-?[0-9.]+)f\)', m.group(1))
    print('static const v32_point_t v32_const_%s[%d] = {' % (name, n))
    for i in range(0, n, 8):
        print('    ' + ' '.join('{%3d,%3d},' % (int(float(a)), int(float(b))) for a, b in pts[i:i + 8]))
    print('};')
print('#endif')
