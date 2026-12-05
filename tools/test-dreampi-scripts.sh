#!/bin/bash
# The DreamPi add-on (host/dreampi/) as the installer ships it:
#  - the one-file installer builds and unpacks to exactly host/dreampi's tracked files;
#  - every shell script parses (bash -n);
#  - the Python scripts use nothing newer than Python 3.5 (DreamPi = Raspbian Stretch):
#    no f-strings, :=, annotations, subprocess capture_output=/text= (all silently broke dcusb0-dcnow once);
#  - dcusb0-dcnow finds the Dreamcast's newest DNS question in dnsmasq's journal.
set -eu
cd "$(dirname "$0")/.."
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
tools/make-dreampi-setup.sh "$t/setup.sh" >/dev/null
bash -n "$t/setup.sh"
mkdir "$t/x"; sed -n '/^__PAYLOAD_BELOW__$/,$p' "$t/setup.sh" | tail -n +2 | base64 -d | tar xzf - -C "$t/x"
diff <(cd "$t/x" && find dreampi -type f | sort) <(git ls-files host/dreampi | sed 's|^host/||' | sort) \
    || { echo "FAIL dreampi installer: payload differs from host/dreampi's tracked files"; exit 1; }
n=0
for f in "$t"/x/dreampi/*; do
    case "$(head -1 "$f")" in
        *bash*|*/sh) bash -n "$f" || { echo "FAIL dreampi: $f does not parse"; exit 1; }; n=$((n+1));;
    esac
done
python3 -I - "$t/x/dreampi" <<'PY'
import ast, os, sys, importlib.machinery, importlib.util, tempfile
d = sys.argv[1]; bad = []
for f in sorted(os.listdir(d)):
    p = os.path.join(d, f)
    if not open(p, errors="replace").readline().startswith("#!/usr/bin/env python3"): continue
    for n in ast.walk(ast.parse(open(p).read(), f)):
        if isinstance(n, ast.JoinedStr): bad.append("%s:%d f-string" % (f, n.lineno))
        if isinstance(n, getattr(ast, "NamedExpr", ())): bad.append("%s:%d :=" % (f, n.lineno))
        if isinstance(n, ast.AnnAssign): bad.append("%s:%d variable annotation" % (f, n.lineno))
        if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef)) and (n.returns or any(a.annotation for a in n.args.args)):
            bad.append("%s:%d annotation" % (f, n.lineno))
        if isinstance(n, ast.keyword) and n.arg in ("capture_output", "text"): bad.append("%s:%d subprocess %s= (3.7)" % (f, n.lineno, n.arg))
        if isinstance(n, ast.AsyncFunctionDef): bad.append("%s:%d async" % (f, n.lineno))
if bad: print("FAIL dreampi Python 3.5:", "; ".join(bad)); sys.exit(1)
l = importlib.machinery.SourceFileLoader("dn", os.path.join(d, "dcusb0-dcnow"))
m = importlib.util.module_from_spec(importlib.util.spec_from_loader("dn", l)); l.exec_module(m)
b = tempfile.mkdtemp()
with open(b + "/journalctl", "w") as f:
    f.write('#!/bin/sh\necho "dnsmasq[1]: query[A] master.quake3arena.com from 192.168.98.12"\n'
            'echo "dnsmasq[1]: query[A] dcnow-2016.appspot.com from 192.168.98.12"\n'
            'echo "dnsmasq[1]: query[A] other.example from 192.168.1.5"\n')
os.chmod(b + "/journalctl", 0o755); os.environ["PATH"] = b + ":" + os.environ["PATH"]
got = m.newest_domain(0, "192.168.98.", set())
if got != "master.quake3arena.com": print("FAIL dcusb0-dcnow: newest domain", got); sys.exit(1)
PY
echo "PASS dreampi add-on: installer payload = host/dreampi, $n shell scripts parse, Python 3.5-safe, dcnow reads the DNS log"
