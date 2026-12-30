#!/bin/bash
# run.sh SCRIPT OUTDIR [DESK]: play a script (see demo.txt) and keep its
# shots as PNG files in OUTDIR (needs python3 with Pillow for the PNGs)
S=$(realpath "$1"); mkdir -p "$2"; O=$(realpath "$2")
D=${3:-$(cd "$(dirname "$0")/../../.." && pwd)/build/deskhost/desk}
D=$(realpath "$D")
(cd "$O" && SCRIPT=$S OUT=$O timeout 120 "$D")
python3 -I -c "
import os, sys
from PIL import Image
o = sys.argv[1]
for f in sorted(os.listdir(o)):
    if f.endswith('.ppm'):
        Image.open(os.path.join(o, f)).save(os.path.join(o, f[:-4] + '.png'))
        os.remove(os.path.join(o, f))
" "$O"
