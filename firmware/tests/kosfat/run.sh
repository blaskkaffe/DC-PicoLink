#!/bin/bash
# The virtual SD card (vcard_model.h) under KallistiOS's own FAT driver, the one openMenu uses:
#   firmware/tests/kosfat/run.sh <KallistiOS source>
# It found what ESP-IDF's FatFs did not (2026-12-22): a whole cluster of zeros written for each new folder, and a
# file's data written before its size.
set -eu
k=$(cd "$1" && pwd); cd "$(dirname "$0")"; o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
mkdir -p "$o/kos" "$o/fat"; cp kos/*.h "$o/kos/"; cp "$k/include/kos/blockdev.h" "$o/kos/"; cp "$k/addons/include/fat/fs_fat.h" "$o/fat/"
python3 -I - "$k/include/kos/fs.h" "$o/kos/fs.h" <<'P'
import re, sys
s = re.sub(r'#include <(kos|arch)/[^>]*>\n', '', open(sys.argv[1]).read())
pre = '''#pragma once
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <stdint.h>
#include <time.h>
#include <limits.h>
typedef struct nmmgr_handler { char pathname[256]; int pid; uint32_t version, flags, type; struct { void *a, *b; } list_ent; } nmmgr_handler_t;
#define NMMGR_FLAGS_NEEDSFREE 1
#define NMMGR_TYPE_VFS 2
#define NMMGR_LIST_INIT {0, 0}
int nmmgr_handler_add(nmmgr_handler_t *); int nmmgr_handler_remove(nmmgr_handler_t *);
'''
open(sys.argv[2], 'w').write(pre + s)
P
gcc -g -w -fsanitize=address -I"$o" -I"$k/addons/libkosfat" -include sys/cdefs.h '-D__BEGIN_DECLS=' '-D__END_DECLS=' -D_GNU_SOURCE -D_off64_t=off64_t '-D__depr(x)=' '-D__RESTRICT=' '-D__packed=__attribute__((packed))' test_kosfat.c "$k"/addons/libkosfat/*.c -o "$o/t"
ASAN_OPTIONS=detect_leaks=0 "$o/t" | tail -20
