#!/usr/bin/env bash
# Downloads benchmark graphs in GBBS/PASGAL .bin format (the format read_bin
# reads) from the PASGAL dataset, https://pasgal-bs.cs.ucr.edu/bin/
#
# Usage: scripts/download_data.sh [small|checkpoint|all] [data_dir]
#
#   small       roadNet-CA_sym.bin (36 MiB), for development
#   checkpoint  (default) small + soc-LiveJournal1.bin, africa_sym.bin,
#               north-america_sym.bin, grid_1000_100000.bin (4.2 GiB in all)
#   all         checkpoint + Germany_sym.bin, RoadUSA_sym.bin,
#               com-orkut_sym.bin, asia_sym.bin, europe_sym.bin,
#               twitter_sym.bin (18.8 GiB in all)
#
# data_dir is the first of: the data_dir argument, $VGC_DATA_DIR, data/ at the
# repo root.
#
# A file whose size equals the server's Content-Length is complete and is
# skipped. Others are fetched into <name>.part, resuming any earlier partial
# download, retried up to $VGC_DATA_ATTEMPTS (default 5) times, and renamed to
# <name> once complete and its header checks out (sizes = file size =
# 24 + 8 * (n + 1) + 4 * m). Exits non-zero if any file could not be fetched.
# $VGC_DATA_URL overrides the server directory (e.g. for a mirror).
set -euo pipefail

server_url=${VGC_DATA_URL:-https://pasgal-bs.cs.ucr.edu/bin}
max_attempts=${VGC_DATA_ATTEMPTS:-5}

small_files=(roadNet-CA_sym.bin)
checkpoint_files=("${small_files[@]}" soc-LiveJournal1.bin africa_sym.bin
  north-america_sym.bin grid_1000_100000.bin)
all_files=("${checkpoint_files[@]}" Germany_sym.bin RoadUSA_sym.bin
  com-orkut_sym.bin asia_sym.bin europe_sym.bin twitter_sym.bin)

usage() {
  echo "usage: scripts/download_data.sh [small|checkpoint|all] [data_dir]"
  echo "  data_dir defaults to \$VGC_DATA_DIR, else data/ at the repo root"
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
  small) set_files=("${small_files[@]}") ;;
  checkpoint) set_files=("${checkpoint_files[@]}") ;;
  all) set_files=("${all_files[@]}") ;;
  *)
    echo "error: unknown set '$set_name'" >&2
    usage >&2
    exit 2
    ;;
esac
if ! [[ $max_attempts =~ ^[1-9][0-9]*$ ]]; then
  echo "error: VGC_DATA_ATTEMPTS must be a positive integer" >&2
  exit 2
fi
repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
data_dir=${2:-${VGC_DATA_DIR:-$repo_root/data}}

# human_size <bytes>: prints e.g. "594.8 MiB".
human_size() {
  awk -v bytes="$1" 'BEGIN {
    split("B KiB MiB GiB TiB", units, " ")
    for (i = 1; bytes >= 1024 && i < 5; i++) bytes /= 1024
    printf(i == 1 ? "%d %s" : "%.1f %s", bytes, units[i])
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
    awk 'tolower($1) == "content-length:" { content_length = $2 }
         END { if (content_length !~ /^[0-9]+$/) exit 1; print content_length }'
}

# check_header <file>: checks that the .bin header matches the file size, the
# way read_bin does; prints the problem and fails otherwise. od reads host
# byte order; .bin files are little-endian, as are the hosts we run on.
check_header() {
  local file_size n m header_sizes
  file_size=$(size_of "$1")
  read -r n m header_sizes < <(od -An -v -t u8 -N 24 "$1" |
    tr -s ' \n' '  ') || true
  if ! [[ ${header_sizes:-} =~ ^[0-9]+$ ]]; then
    echo "  error: $1 is too short for a .bin header" >&2
    return 1
  fi
  if [[ $header_sizes != "$file_size" ]] ||
    ((24 + 8 * (n + 1) + 4 * m != file_size)); then
    echo "  error: $1: header n=$n m=$m sizes=$header_sizes does not match" \
      "its size of $file_size bytes" >&2
    return 1
  fi
  echo "  header ok: n=$n m=$m"
}

# fetch <file_name> <server_size>: downloads <file_name> into
# <file_name>.part, resuming and retrying, then checks it and renames it to
# <file_name>.
fetch() {
  local file_name=$1 server_size=$2 part_path=$data_dir/$1.part
  local part_size attempt=0 curl_stats got_size seconds speed
  local progress_options=(-sS)
  if [[ -t 2 ]]; then
    progress_options=(--progress-bar)
  fi
  while true; do
    part_size=$(size_of "$part_path")
    if ((part_size > server_size)); then
      echo "  $part_path is larger than the server file; starting over"
      rm -f -- "$part_path"
      part_size=0
    fi
    if ((part_size == server_size)); then
      break
    fi
    if ((attempt == max_attempts)); then
      echo "  error: $file_name: giving up after $max_attempts attempts" \
        "($(human_size "$part_size") of $(human_size "$server_size") kept" \
        "in $part_path)" >&2
      return 1
    fi
    attempt=$((attempt + 1))
    if ((attempt > 1)); then
      echo "  attempt $attempt of $max_attempts in $((5 * (attempt - 1)))s"
      sleep $((5 * (attempt - 1)))
    fi
    if ((part_size > 0)); then
      echo "  resuming at $(human_size "$part_size")"
    fi
    if curl_stats=$(curl -fL "${progress_options[@]}" --connect-timeout 30 \
      --speed-limit 10240 --speed-time 60 -C - -o "$part_path" \
      -w '%{size_download} %{time_total} %{speed_download}' \
      "$server_url/$file_name"); then
      read -r got_size seconds speed <<<"$curl_stats"
      echo "  got $(human_size "$got_size") in ${seconds%.*}s" \
        "($(human_size "${speed%.*}")/s)"
    else
      echo "  curl failed (exit $?)" >&2
    fi
    transferred_size=$((transferred_size + $(size_of "$part_path") - part_size))
  done
  if ! check_header "$part_path"; then
    rm -f -- "$part_path"
    echo "  removed $part_path; rerun to download it again" >&2
    return 1
  fi
  mv -f -- "$part_path" "$data_dir/$file_name"
}

trap 'echo >&2; echo "interrupted: partial downloads are kept as *.part;" \
  "rerun to resume" >&2; exit 130' INT TERM

mkdir -p -- "$data_dir"
echo "PASGAL graphs, set '$set_name' (${#set_files[@]} files):" \
  "$server_url -> $data_dir"

# Plan: every file's server size and local state, before downloading anything.
server_sizes=()
total_size=0
download_size=0
for file_name in "${set_files[@]}"; do
  if ! server_size=$(remote_size "$server_url/$file_name"); then
    echo "error: cannot get the size of $server_url/$file_name" \
      "(server unreachable or no such file)" >&2
    exit 1
  fi
  server_sizes+=("$server_size")
  local_size=$(size_of "$data_dir/$file_name")
  part_size=$(size_of "$data_dir/$file_name.part")
  if [[ -f $data_dir/$file_name ]] && ((local_size == server_size)); then
    local_state=complete
  elif [[ -f $data_dir/$file_name ]]; then
    local_state="size $local_size differs from the server; will download again"
    download_size=$((download_size + server_size))
  elif ((part_size > 0 && part_size <= server_size)); then
    local_state="partial, $(human_size "$part_size") done"
    download_size=$((download_size + server_size - part_size))
  else
    local_state=missing
    download_size=$((download_size + server_size))
  fi
  total_size=$((total_size + server_size))
  printf '  %-26s %10s  %s\n' "$file_name" "$(human_size "$server_size")" \
    "$local_state"
done
free_space=$(($(df -Pk -- "$data_dir" | awk 'NR == 2 { print $4 }') * 1024))
echo "total $(human_size "$total_size"), to download" \
  "$(human_size "$download_size"), free on disk $(human_size "$free_space")"
if ((download_size > free_space)); then
  echo "error: not enough free space in $data_dir" >&2
  exit 1
fi

downloaded_count=0
skipped_count=0
transferred_size=0
failed_files=()
for i in "${!set_files[@]}"; do
  file_name=${set_files[i]}
  server_size=${server_sizes[i]}
  echo "[$((i + 1))/${#set_files[@]}] $file_name ($(human_size "$server_size"))"
  if [[ -f $data_dir/$file_name ]] &&
    (($(size_of "$data_dir/$file_name") == server_size)); then
    if check_header "$data_dir/$file_name"; then
      echo "  already complete, skipped"
      skipped_count=$((skipped_count + 1))
    else
      echo "  delete $data_dir/$file_name and rerun to download it again" >&2
      failed_files+=("$file_name")
    fi
  elif fetch "$file_name" "$server_size"; then
    downloaded_count=$((downloaded_count + 1))
  else
    failed_files+=("$file_name")
  fi
done

echo "summary: ${#set_files[@]} files ($(human_size "$total_size")) in" \
  "$data_dir: $downloaded_count downloaded, $skipped_count already complete," \
  "${#failed_files[@]} failed; $(human_size "$transferred_size") transferred" \
  "in ${SECONDS}s"
if ((${#failed_files[@]} > 0)); then
  echo "error: failed: ${failed_files[*]}" >&2
  exit 1
fi
