#!/usr/bin/env bash
# Downloads benchmark graphs in GBBS/PASGAL .bin format (the format read_bin
# reads) from the PASGAL dataset, https://pasgal-bs.cs.ucr.edu/bin/
#
# Usage: scripts/download_data.sh [small|checkpoint|all] [dir]
#
#   small       roadNet-CA_sym.bin (36 MiB), for development
#   checkpoint  (default) small + soc-LiveJournal1.bin, africa_sym.bin,
#               north-america_sym.bin, grid_1000_100000.bin (4.2 GiB in all)
#   all         checkpoint + Germany_sym.bin, RoadUSA_sym.bin,
#               com-orkut_sym.bin, asia_sym.bin, europe_sym.bin,
#               twitter_sym.bin (18.8 GiB in all)
#
# dir is the first of: the dir argument, $VGC_DATA_DIR, data/ at the repo root.
#
# A file whose size equals the server's Content-Length is complete and is
# skipped. Others are fetched into <name>.part, resuming any earlier partial
# download, retried up to $VGC_DATA_ATTEMPTS (default 5) times, and renamed to
# <name> once complete and its header checks out (sizes = file size =
# 24 + 8 * (n + 1) + 4 * m). Exits non-zero if any file could not be fetched.
# $VGC_DATA_URL overrides the server directory (e.g. for a mirror).
set -euo pipefail

base_url=${VGC_DATA_URL:-https://pasgal-bs.cs.ucr.edu/bin}
attempts=${VGC_DATA_ATTEMPTS:-5}

small=(roadNet-CA_sym.bin)
checkpoint=("${small[@]}" soc-LiveJournal1.bin africa_sym.bin
  north-america_sym.bin grid_1000_100000.bin)
all=("${checkpoint[@]}" Germany_sym.bin RoadUSA_sym.bin com-orkut_sym.bin
  asia_sym.bin europe_sym.bin twitter_sym.bin)

usage() {
  echo "usage: scripts/download_data.sh [small|checkpoint|all] [dir]"
  echo "  dir defaults to \$VGC_DATA_DIR, else data/ at the repo root"
}

if [[ ${1:-} == -h || ${1:-} == --help ]]; then
  usage
  exit 0
fi
if [[ $# -gt 2 ]]; then
  usage >&2
  exit 2
fi
set_name=${1:-checkpoint}
case $set_name in
  small) files=("${small[@]}") ;;
  checkpoint) files=("${checkpoint[@]}") ;;
  all) files=("${all[@]}") ;;
  *)
    echo "error: unknown set '$set_name'" >&2
    usage >&2
    exit 2
    ;;
esac
if ! [[ $attempts =~ ^[1-9][0-9]*$ ]]; then
  echo "error: VGC_DATA_ATTEMPTS must be a positive integer" >&2
  exit 2
fi
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
dir=${2:-${VGC_DATA_DIR:-$root/data}}

# human <bytes>: prints e.g. "594.8 MiB".
human() {
  awk -v b="$1" 'BEGIN {
    split("B KiB MiB GiB TiB", u, " ")
    for (i = 1; b >= 1024 && i < 5; i++) b /= 1024
    printf(i == 1 ? "%d %s" : "%.1f %s", b, u[i])
  }'
}

# size_of <file>: prints its size in bytes, or 0 if it does not exist.
size_of() {
  if [[ -f $1 ]]; then
    echo $(($(wc -c <"$1")))
  else
    echo 0
  fi
}

# remote_size <url>: prints the server's Content-Length (after redirects).
remote_size() {
  curl -fsSIL --retry 3 --retry-connrefused --connect-timeout 30 \
    --max-time 120 "$1" | tr -d '\r' |
    awk 'tolower($1) == "content-length:" { n = $2 }
         END { if (n !~ /^[0-9]+$/) exit 1; print n }'
}

# check_header <file>: checks that the .bin header matches the file size, the
# way read_bin does; prints the problem and fails otherwise. od reads host
# byte order; .bin files are little-endian, as are the hosts we run on.
check_header() {
  local size n m sizes
  size=$(size_of "$1")
  read -r n m sizes < <(od -An -v -t u8 -N 24 "$1" | tr -s ' \n' '  ') || true
  if ! [[ ${sizes:-} =~ ^[0-9]+$ ]]; then
    echo "  error: $1 is too short for a .bin header" >&2
    return 1
  fi
  if [[ $sizes != "$size" ]] || ((24 + 8 * (n + 1) + 4 * m != size)); then
    echo "  error: $1: header n=$n m=$m sizes=$sizes does not match its size" \
      "of $size bytes" >&2
    return 1
  fi
  echo "  header ok: n=$n m=$m"
}

# fetch <name> <size>: downloads <name> into <name>.part, resuming and
# retrying, then checks it and renames it to <name>.
fetch() {
  local name=$1 want=$2 part=$dir/$1.part have try=0 out got secs speed
  local progress=(-sS)
  if [[ -t 2 ]]; then
    progress=(--progress-bar)
  fi
  while true; do
    have=$(size_of "$part")
    if ((have > want)); then
      echo "  $part is larger than the server file; starting over"
      rm -f -- "$part"
      have=0
    fi
    if ((have == want)); then
      break
    fi
    if ((try == attempts)); then
      echo "  error: $name: giving up after $attempts attempts" \
        "($(human "$have") of $(human "$want") kept in $part)" >&2
      return 1
    fi
    try=$((try + 1))
    if ((try > 1)); then
      echo "  attempt $try of $attempts in $((5 * (try - 1)))s"
      sleep $((5 * (try - 1)))
    fi
    if ((have > 0)); then
      echo "  resuming at $(human "$have")"
    fi
    if out=$(curl -fL "${progress[@]}" --connect-timeout 30 \
      --speed-limit 10240 --speed-time 60 -C - -o "$part" \
      -w '%{size_download} %{time_total} %{speed_download}' \
      "$base_url/$name"); then
      read -r got secs speed <<<"$out"
      echo "  got $(human "$got") in ${secs%.*}s ($(human "${speed%.*}")/s)"
    else
      echo "  curl failed (exit $?)" >&2
    fi
    transferred=$((transferred + $(size_of "$part") - have))
  done
  if ! check_header "$part"; then
    rm -f -- "$part"
    echo "  removed $part; rerun to download it again" >&2
    return 1
  fi
  mv -f -- "$part" "$dir/$name"
}

trap 'echo >&2; echo "interrupted: partial downloads are kept as *.part;" \
  "rerun to resume" >&2; exit 130' INT TERM

mkdir -p -- "$dir"
echo "PASGAL graphs, set '$set_name' (${#files[@]} files): $base_url -> $dir"

# Plan: every file's server size and local state, before downloading anything.
sizes=()
total=0
need=0
for name in "${files[@]}"; do
  if ! want=$(remote_size "$base_url/$name"); then
    echo "error: cannot get the size of $base_url/$name" \
      "(server unreachable or no such file)" >&2
    exit 1
  fi
  sizes+=("$want")
  have=$(size_of "$dir/$name")
  part=$(size_of "$dir/$name.part")
  if [[ -f $dir/$name ]] && ((have == want)); then
    state=complete
  elif [[ -f $dir/$name ]]; then
    state="size $have differs from the server; will download again"
    need=$((need + want))
  elif ((part > 0 && part <= want)); then
    state="partial, $(human "$part") done"
    need=$((need + want - part))
  else
    state=missing
    need=$((need + want))
  fi
  total=$((total + want))
  printf '  %-26s %10s  %s\n' "$name" "$(human "$want")" "$state"
done
free=$(($(df -Pk -- "$dir" | awk 'NR == 2 { print $4 }') * 1024))
echo "total $(human "$total"), to download $(human "$need"), free on disk" \
  "$(human "$free")"
if ((need > free)); then
  echo "error: not enough free space in $dir" >&2
  exit 1
fi

done_count=0
transferred=0
skipped=0
failed=()
for i in "${!files[@]}"; do
  name=${files[i]}
  want=${sizes[i]}
  echo "[$((i + 1))/${#files[@]}] $name ($(human "$want"))"
  if [[ -f $dir/$name ]] && (($(size_of "$dir/$name") == want)); then
    if check_header "$dir/$name"; then
      echo "  already complete, skipped"
      skipped=$((skipped + 1))
    else
      echo "  delete $dir/$name and rerun to download it again" >&2
      failed+=("$name")
    fi
  elif fetch "$name" "$want"; then
    done_count=$((done_count + 1))
  else
    failed+=("$name")
  fi
done

echo "summary: ${#files[@]} files ($(human "$total")) in $dir:" \
  "$done_count downloaded, $skipped already complete, ${#failed[@]} failed;" \
  "$(human "$transferred") transferred in ${SECONDS}s"
if ((${#failed[@]} > 0)); then
  echo "error: failed: ${failed[*]}" >&2
  exit 1
fi
