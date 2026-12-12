#!/usr/bin/env bash
set -euo pipefail
tmp=$(mktemp -d build/video-test.XXXXXX)
trap 'rm -rf "$tmp"' EXIT

# Same lossless frames, reversed. A black spacer separates the two patterns.
a="$tmp/a clip's.mkv"
ffmpeg -v error -f lavfi -i 'color=red:s=32x32:r=4:d=0.75,drawbox=0:0:6:32:black:fill' \
    -f lavfi -i 'color=black:s=32x32:r=4:d=0.5' \
    -f lavfi -i 'color=blue:s=32x32:r=4:d=0.75,drawbox=26:0:6:32:black:fill' \
    -filter_complex 'concat=n=3:v=1:a=0' -c:v ffv1 "$a"
ffmpeg -v error -i "$a" -vf reverse -c:v ffv1 "$tmp/b.mkv"
# One pulse inside red, one straddling the 750 ms cut. First audio PTS is 300 ms.
ffmpeg -v error -i "$a" -itsoffset 0.3 -f lavfi \
    -i "aevalsrc='0.5*(lt(t,0.02)+between(t,0.44,0.4599))':s=8000:d=1" \
    -c:v copy -c:a pcm_s16le "$tmp/c.mkv"
printf '%s\n' "$a" "$tmp"/{b,c}.mkv > "$tmp/paths"
build/video extract < "$tmp/paths" > "$tmp/docs"
build/video extract < "$tmp/paths" | cmp - "$tmp/docs"
mapfile -t docs < "$tmp/docs"
[[ ${#docs[@]} == 3 && ${docs[0]} != *onset* && ${docs[2]} == *vid_onset_level* ]]
bands() { tr ' ' '\n' <<< "$1" | grep '^vid_kf_hash'; }
[[ $(bands "${docs[0]}" | wc -l) -gt 8 ]]
diff <(bands "${docs[0]}") <(bands "${docs[1]}")
build/video inspect "$tmp/c.mkv" > "$tmp/events"
grep -qx 'onset 300 320' "$tmp/events"
grep -qx 'onset 740 760' "$tmp/events"
build/video intervals < "$tmp/events" | tr ' ' '\n' > "$tmp/atoms"
grep -qx vid_during_onset_c48 "$tmp/atoms"
grep -qx vid_overlaps_c48_onset "$tmp/atoms"

echo > "$tmp/empty"
build/yoneda build "$tmp/index" "$tmp/docs" "$tmp/empty"
ids() {
    build/duckdb -unsigned -bail -list -noheader -c "
        LOAD './build/yoneda.duckdb_extension';
        ATTACH '$tmp/index' AS clips (TYPE yoneda, READ_ONLY);
        SELECT id FROM yoneda_search('clips', '$1', expand=false) ORDER BY id;"
}
[[ $(ids vid_before_c48_c3) == $'1\n3' ]]
[[ $(ids vid_before_c3_c48) == 2 ]]
first=$(awk '$1 ~ /^h/ && $2 == 0 {print $1}' "$tmp/events")
last=$(awk '$1 ~ /^h/ && $3 == 2000 {print $1}' "$tmp/events")
[[ $(ids "vid_before_${first}_${last}") == $'1\n3' ]]
[[ $(ids "vid_before_${last}_${first}") == 2 ]]
[[ $(ids vid_overlaps_c48_onset) == 3 ]]
[[ $(ids vid_during_onset_c48) == 3 ]]
pair() { printf 'a 10 20\nb %s\n' "$1" | build/video intervals; }
[[ $(pair '21 30') == 'vid_a vid_b vid_before_a_b' ]]
[[ $(pair '20 30') == 'vid_a vid_b vid_meets_a_b' ]]
[[ $(pair '11 21') == 'vid_a vid_b vid_overlaps_a_b' ]]
[[ $(pair '9 19') == 'vid_a vid_b vid_overlaps_b_a' ]]
[[ $(pair '9 21') == 'vid_a vid_b vid_during_a_b' ]]
for span in '10 20' '10 21' '9 20'; do [[ $(pair "$span") == 'vid_a vid_b' ]]; done
for span in '10 10' '20 10' '-1 20' '10 20 junk'; do
    if pair "$span" 2>/dev/null; then exit 1; fi
done
if build/video extract <<< "$tmp/docs" 2>/dev/null; then exit 1; fi
echo 'Video checks passed'
