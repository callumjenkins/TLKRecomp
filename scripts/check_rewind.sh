#!/usr/bin/env bash
# Rewinds a run at several frames and plays on with the same per-frame input. It must end on the same frame and
# WRAM as a run that never rewound, and its input recording must replay to them too. Also checks that keeping the
# ring changes nothing on its own, and that a state load empties it.
#
# usage: scripts/check_rewind.sh [-b tlk_sdl] [-r ROM] [END]
set -euo pipefail
ROOT=$(cd -- "$(dirname -- "$0")/.." && pwd)
bin="$ROOT/build/tlk_sdl" rom=""
while getopts b:r: o; do
    case $o in b) bin=$OPTARG ;; r) rom=$OPTARG ;; *) exit 2 ;; esac
done
shift $((OPTIND - 1))
end=${1:-4000}
for r in "$rom" "$ROOT/Lion King, The (USA).sfc" "$ROOT/../Lion King, The (USA).sfc"; do
    [ -n "$r" ] && [ -f "$r" ] && { rom=$r; break; }
done
[ -f "$rom" ] || { echo "no ROM: pass -r" >&2; exit 2; }
export SDL_VIDEO_DRIVER=${SDL_VIDEO_DRIVER:-dummy}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
printf 'rewind_seconds = 0\n' > "$work/off.ini"
printf 'rewind_seconds = 60\n' > "$work/on.ini"

# Host pad words, one per frame: Start through the title and menus, then running right with jumps and roars.
python3 - "$work/play.tape" "$end" <<'EOF'
import random, struct, sys
B, Y, START, RIGHT, LEFT = 1 << 0, 1 << 1, 1 << 3, 1 << 7, 1 << 6
rng, words = random.Random(1), []
for f in range(int(sys.argv[2])):
    if f < 1200:
        w = START if f % 120 in range(60, 66) else 0
    else:
        w = RIGHT if rng.random() < 0.8 else LEFT
        if rng.random() < 0.15: w |= B
        if rng.random() < 0.05: w |= Y
    words.append(w)
open(sys.argv[1], "wb").write(struct.pack("<%dH" % len(words), *words))
EOF

run() { "$bin" --rom "$rom" --config "$work/$1.ini" --no-audio --no-pace --frames "$end" "${@:2}" 2>/dev/null; }
hashes() { grep -E '^(frame|wram)_sha256=' | tr '\n' ' '; }
fail=0
check() {   # label, got, want
    if [ "$2" = "$3" ]; then echo "MATCH    $1"; else echo "MISMATCH $1"; echo "  got  $2"; echo "  want $3"; fail=1; fi
}

straight=$(run off --input-raw "$work/play.tape" --hash-at $((end - 60)))
want=$(hashes <<<"$straight")
early=$(sed -n 's/^frame=[0-9]* \(frame_sha256=[0-9a-f]*\).*/\1/p' <<<"$straight")
[ -n "$early" ] && ! grep -q "$early" <<<"$want" && echo "MATCH    the picture changes over the last second" \
    || { echo "MISMATCH the picture at $((end - 60)) is the last one, so a match would prove nothing"; fail=1; }

check "keeping the ring changes nothing" "$(run on --input-raw "$work/play.tape" | hashes)" "$want"

out=$(run on --input-raw "$work/play.tape" --record "$work/kept.rec" --rewind-at 1500:50,2500:100,3200:7)
grep '^rewound' <<<"$out" | sed 's/^/         /'
[ "$(grep -c '^rewound' <<<"$out")" = 3 ] || { echo "MISMATCH want 3 rewinds"; fail=1; }
check "rewound three times, same input" "$(hashes <<<"$out")" "$want"
check "the recording is the kept timeline" "$(cmp -s "$work/kept.rec" <(head -c $((end * 2)) "$work/play.tape") && echo same)" "same"
check "the recording replays" "$(run off --input-raw "$work/kept.rec" | hashes)" "$want"

# Loaded at 900 back to 600: by 1203 the ring holds only what came after the load, from 606.
got=$(run on --input-raw "$work/play.tape" --save-at 600 "$work/s.state" --load-at 900 "$work/s.state" \
    --rewind-at 1203:200 | sed -n 's/^rewound //p')
check "a state load empties the ring" "$got" "at_frame=1203 -> 606"

[ $fail = 0 ] && echo "REWIND MATCH" || { echo "REWIND MISMATCH"; exit 1; }
