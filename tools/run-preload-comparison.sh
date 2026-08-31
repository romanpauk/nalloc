#!/usr/bin/env bash

set -euo pipefail

repository_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
workload=${repository_root}/build/benchmark/benchmarks/nalloc_preload_workload
nalloc_library=${repository_root}/build/benchmark/libnalloc.so
output=
repetitions=5
pair_budget=0
warmup_pairs=
warmup_bytes=
cpu_list=
single_cpu=
timeout_seconds=180
quick=0
discover=1
declare -a requested_cases=()
declare -a extra_allocators=()

usage() {
  printf '%s\n' \
    "usage: $0 [OPTIONS]" \
    "  --workload PATH       workload executable" \
    "  --nalloc PATH         libnalloc.so to compare" \
    "  --output PATH         raw result file (must not already exist)" \
    "  --repetitions N       samples per allocator and case (default: 5)" \
    "  --pair-budget N       cap each non-quick case near N measured pairs" \
    "  --warmup-pairs N      cap warmup by allocation/free pairs" \
    "  --warmup-bytes N      cap warmup by aggregate requested bytes" \
    "  --single-cpu CPU      taskset CPU for one-thread cases" \
    "  --cpu-list LIST       taskset CPU list for threaded cases" \
    "  --timeout SECONDS     timeout per child (default: 180)" \
    "  --case NAME           run one named case; may be repeated" \
    "  --allocator NAME=PATH add another preload allocator" \
    "  --no-discovery        skip jemalloc/mimalloc/TCMalloc discovery" \
    "  --quick               one repetition, short rounds and warmup" \
    "  --help                show this help"
}

parse_positive_integer() {
  [[ $1 =~ ^[1-9][0-9]*$ ]]
}

while (($# != 0)); do
  case $1 in
  --workload)
    (($# >= 2)) || { usage >&2; exit 2; }
    workload=$2
    shift 2
    ;;
  --nalloc)
    (($# >= 2)) || { usage >&2; exit 2; }
    nalloc_library=$2
    shift 2
    ;;
  --output)
    (($# >= 2)) || { usage >&2; exit 2; }
    output=$2
    shift 2
    ;;
  --repetitions)
    (($# >= 2)) || { usage >&2; exit 2; }
    parse_positive_integer "$2" || { printf 'invalid repetitions: %s\n' "$2" >&2; exit 2; }
    repetitions=$2
    shift 2
    ;;
  --pair-budget)
    (($# >= 2)) || { usage >&2; exit 2; }
    parse_positive_integer "$2" && ((${#2} <= 12)) || {
      printf 'invalid pair budget: %s\n' "$2" >&2
      exit 2
    }
    pair_budget=$2
    shift 2
    ;;
  --warmup-pairs)
    (($# >= 2)) || { usage >&2; exit 2; }
    parse_positive_integer "$2" && ((${#2} <= 12)) || {
      printf 'invalid warmup pair budget: %s\n' "$2" >&2
      exit 2
    }
    warmup_pairs=$2
    shift 2
    ;;
  --warmup-bytes)
    (($# >= 2)) || { usage >&2; exit 2; }
    parse_positive_integer "$2" && ((${#2} <= 12)) || {
      printf 'invalid warmup byte budget: %s\n' "$2" >&2
      exit 2
    }
    warmup_bytes=$2
    shift 2
    ;;
  --cpu-list)
    (($# >= 2)) || { usage >&2; exit 2; }
    cpu_list=$2
    shift 2
    ;;
  --single-cpu)
    (($# >= 2)) || { usage >&2; exit 2; }
    [[ $2 =~ ^[0-9]+$ ]] || { printf 'invalid CPU: %s\n' "$2" >&2; exit 2; }
    single_cpu=$2
    shift 2
    ;;
  --timeout)
    (($# >= 2)) || { usage >&2; exit 2; }
    parse_positive_integer "$2" || { printf 'invalid timeout: %s\n' "$2" >&2; exit 2; }
    timeout_seconds=$2
    shift 2
    ;;
  --case)
    (($# >= 2)) || { usage >&2; exit 2; }
    requested_cases+=("$2")
    shift 2
    ;;
  --allocator)
    (($# >= 2)) || { usage >&2; exit 2; }
    extra_allocators+=("$2")
    shift 2
    ;;
  --no-discovery)
    discover=0
    shift
    ;;
  --quick)
    quick=1
    shift
    ;;
  --help | -h)
    usage
    exit 0
    ;;
  *)
    printf 'unknown option: %s\n' "$1" >&2
    usage >&2
    exit 2
    ;;
  esac
done

if ((quick != 0)); then
  repetitions=1
  if ((pair_budget != 0)); then
    printf '%s\n' '--quick and --pair-budget are mutually exclusive' >&2
    exit 2
  fi
fi

[[ -x $workload ]] || { printf 'workload is not executable: %s\n' "$workload" >&2; exit 2; }
[[ -r $nalloc_library ]] || { printf 'nalloc library is not readable: %s\n' "$nalloc_library" >&2; exit 2; }
if [[ -n $cpu_list || -n $single_cpu ]]; then
  command -v taskset >/dev/null || { printf 'taskset is required for --cpu-list\n' >&2; exit 2; }
fi
command -v timeout >/dev/null || { printf 'timeout is required\n' >&2; exit 2; }

if [[ -z $output ]]; then
  output=${repository_root}/benchmark-results/$(date -u +%Y-%m-%dT%H%M%SZ)-preload-comparison.txt
fi
[[ ! -e $output ]] || { printf 'output already exists: %s\n' "$output" >&2; exit 2; }
mkdir -p "$(dirname "$output")"

declare -a allocator_names=()
declare -a allocator_paths=()
declare -a skipped_allocators=()

add_allocator() {
  local name=$1
  local path=$2
  [[ $name =~ ^[A-Za-z0-9_.-]+$ ]] || { printf 'invalid allocator name: %s\n' "$name" >&2; exit 2; }
  if [[ -n $path && ! -r $path ]]; then
    printf 'allocator library is not readable: %s\n' "$path" >&2
    exit 2
  fi
  local existing
  for existing in "${allocator_names[@]}"; do
    [[ $existing != "$name" ]] || { printf 'duplicate allocator name: %s\n' "$name" >&2; exit 2; }
  done
  allocator_names+=("$name")
  allocator_paths+=("$path")
}

find_dynamic_library() {
  local expression=$1
  command -v ldconfig >/dev/null || return 1
  ldconfig -p 2>/dev/null | awk -v expression="$expression" '$1 ~ expression {print $NF; exit}'
}

discover_allocator() {
  local name=$1
  local expression=$2
  local path
  path=$(find_dynamic_library "$expression" || true)
  if [[ -n $path ]]; then
    add_allocator "$name" "$path"
  else
    skipped_allocators+=("$name:not-installed")
  fi
}

add_allocator system ''
add_allocator nalloc "$nalloc_library"
if ((discover != 0)); then
  discover_allocator jemalloc '^libjemalloc[.]so'
  discover_allocator mimalloc '^libmimalloc[.]so'
  discover_allocator tcmalloc '^libtcmalloc(_minimal)?[.]so'
fi
for specification in "${extra_allocators[@]}"; do
  [[ $specification == *=* ]] || { printf 'allocator must be NAME=PATH: %s\n' "$specification" >&2; exit 2; }
  name=${specification%%=*}
  path=${specification#*=}
  [[ -n $name && -n $path ]] || { printf 'allocator must be NAME=PATH: %s\n' "$specification" >&2; exit 2; }
  add_allocator "$name" "$path"
done

# ID | mode | sizes | rounds | batch | threads
declare -a cases=(
  'small-lifo-batch1|local-lifo|64|10000000|1|1'
  'small-lifo-batch64|local-lifo|64|156250|64|1'
  'small-fifo-batch64|local-fifo|64|156250|64|1'
  'small-mixed-fifo|local-fifo|128,256,1024,2048,8192,16384,32768|156250|64|1'
  'small-2k-fifo|local-fifo|2048|156250|64|1'
  'small-2k-touch-batch1|local-lifo-touch|2048|100000|1|1'
  'small-cutover-fifo|local-fifo|32768|50000|32|1'
  'small-cutover-touch-batch1|local-lifo-touch|32768|100000|1|1'
  'medium-128k-batch1|local-lifo|131072|100000|1|1'
  'medium-128k-fifo-batch512|local-fifo|131072|2048|512|1'
  'medium-128k-touch-batch1|local-lifo-touch|131072|100000|1|1'
  'medium-mixed-fifo|local-fifo|36864,69632,135168,266240,528384,1048576|32768|12|1'
  'medium-mixed-touch|local-fifo-touch|36864,135168,528384|1024|12|1'
  'large-over-cutover-batch1|local-lifo|1048577|100000|1|1'
  'large-over-cutover-batch8|local-fifo|1048577|20000|8|1'
  'large-2m-batch4|local-fifo|2097152|20000|4|1'
  'large-2m-touch|local-lifo-touch|2097152|256|4|1'
  'phase-change-small-to-small|phase-change-touch|32768,64|1|512|1'
  'phase-change-small-to-medium|phase-change-touch|32768,131072|1|512|1'
  'phase-change-medium-to-small|phase-change-touch|131072,32768|1|512|1'
  'phase-change-medium-to-large|phase-change-touch|131072,2097152|1|32|1'
  'phase-change-large-to-medium|phase-change-touch|2097152,131072|1|32|1'
  'phase-cycle-medium-small|phase-cycle-touch|131072,32768|8|512|1'
  'mixed-lifetime-small|mixed-lifetime|64,256,2048,16384|50000|128|1'
  'mixed-lifetime-runs|mixed-lifetime|36864,69632,135168,266240|20000|32|1'
  'remote-small|remote-free|64|50000|256|2'
  'remote-medium|remote-free|32768|20000|64|2'
  'remote-large|remote-free|1048577|10000|8|2'
  'thread-local-2|thread-local|64|50000|256|2'
  'thread-local-4|thread-local|64|50000|256|4'
  'thread-local-8|thread-local|64|50000|256|8'
)

case_selected() {
  local candidate=$1
  ((${#requested_cases[@]} == 0)) && return 0
  local requested
  for requested in "${requested_cases[@]}"; do
    [[ $candidate == "$requested" ]] && return 0
  done
  return 1
}

for requested in "${requested_cases[@]}"; do
  found=0
  for row in "${cases[@]}"; do
    IFS='|' read -r case_id _ <<<"$row"
    [[ $case_id != "$requested" ]] || found=1
  done
  ((found != 0)) || { printf 'unknown case: %s\n' "$requested" >&2; exit 2; }
done

if [[ -z $warmup_pairs ]] && ((quick != 0)); then
  warmup_pairs=4096
elif [[ -z $warmup_pairs ]]; then
  warmup_pairs=1048576
fi
if [[ -z $warmup_bytes ]] && ((quick != 0)); then
  warmup_bytes=67108864
elif [[ -z $warmup_bytes ]]; then
  warmup_bytes=1073741824
fi

exec > >(tee "$output") 2>&1

printf 'nalloc preload allocator comparison\n'
printf 'timestamp_utc=%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
printf 'git_commit=%s\n' "$(git -C "$repository_root" rev-parse HEAD 2>/dev/null || printf unknown)"
printf 'git_status_begin\n'
git -C "$repository_root" status --short 2>/dev/null || true
printf 'git_status_end\n'
printf 'uname=%s\n' "$(uname -a)"
printf 'libc=%s\n' "$(ldd --version 2>&1 | head -n 1)"
printf 'workload=%s\n' "$workload"
printf 'repetitions=%s quick=%s pair_budget=%s single_cpu=%s cpu_list=%s timeout_seconds=%s warmup_pairs=%s warmup_bytes=%s\n' \
  "$repetitions" "$quick" "${pair_budget:-0}" \
  "${single_cpu:-unbound}" "${cpu_list:-unbound}" "$timeout_seconds" \
  "$warmup_pairs" "$warmup_bytes"
environment_report=${repository_root}/build/benchmark/nalloc_environment_report
if [[ -x $environment_report ]]; then
  printf 'environment_report_begin\n'
  "$environment_report"
  printf 'environment_report_end\n'
fi
for index in "${!allocator_names[@]}"; do
  printf 'allocator name=%s preload=%s\n' "${allocator_names[index]}" "${allocator_paths[index]:-system-default}"
  if [[ -n ${allocator_paths[index]} ]]; then
    sha256sum "${allocator_paths[index]}" || true
  fi
done
for skipped in "${skipped_allocators[@]}"; do
  printf 'skipped_allocator=%s\n' "$skipped"
done

run_sample() {
  local allocator_name=$1
  local preload=$2
  local case_id=$3
  local mode=$4
  local sizes=$5
  local rounds=$6
  local batch=$7
  local threads=$8
  local repetition=$9
  local affinity=$cpu_list
  if [[ $threads == 1 && -n $single_cpu ]]; then
    affinity=$single_cpu
  fi
  local -a command_line=(
    env -u LD_PRELOAD
    "NALLOC_BENCHMARK_WARMUP_PAIRS=$warmup_pairs"
    "NALLOC_BENCHMARK_WARMUP_BYTES=$warmup_bytes"
  )
  if [[ -n $preload ]]; then
    command_line+=("LD_PRELOAD=$preload")
  fi
  command_line+=(timeout "$timeout_seconds")
  if [[ -n $affinity ]]; then
    command_line+=(taskset -c "$affinity")
  fi
  command_line+=("$workload" "$mode" "$sizes" "$rounds" "$batch" "$threads")

  printf 'command allocator=%s case=%s repetition=%s' "$allocator_name" "$case_id" "$repetition"
  printf ' %q' "${command_line[@]}"
  printf '\n'
  local sample_output
  local status
  set +e
  sample_output=$("${command_line[@]}" 2>&1)
  status=$?
  set -e
  if ((status != 0)); then
    printf 'sample_failed allocator=%s case=%s repetition=%s status=%s output=%q\n' \
      "$allocator_name" "$case_id" "$repetition" "$status" "$sample_output"
    return "$status"
  fi
  [[ $sample_output == workload=* ]] || {
    printf 'sample_invalid allocator=%s case=%s repetition=%s output=%q\n' \
      "$allocator_name" "$case_id" "$repetition" "$sample_output"
    return 1
  }
  printf 'sample allocator=%s case=%s repetition=%s %s\n' \
    "$allocator_name" "$case_id" "$repetition" "$sample_output"
}

for row in "${cases[@]}"; do
  IFS='|' read -r case_id mode sizes rounds batch threads <<<"$row"
  case_selected "$case_id" || continue
  if ((quick != 0)); then
    rounds=8
  elif ((pair_budget != 0)); then
    pairs_per_round=$batch
    if [[ $mode == thread-local ]]; then
      pairs_per_round=$((batch * threads))
    elif [[ $mode == mixed-lifetime ]]; then
      pairs_per_round=$((batch - (batch + 3) / 4))
    elif [[ $mode == phase-cycle-touch ]]; then
      pairs_per_round=$((batch * 2))
    fi
    rounds=$(((pair_budget + pairs_per_round - 1) / pairs_per_round))
  fi
  for ((repetition = 1; repetition <= repetitions; ++repetition)); do
    for allocator_index in "${!allocator_names[@]}"; do
      run_sample "${allocator_names[allocator_index]}" \
        "${allocator_paths[allocator_index]}" "$case_id" "$mode" "$sizes" \
        "$rounds" "$batch" "$threads" "$repetition"
    done
  done
done

printf 'comparison_complete=1\n'
