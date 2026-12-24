# shellcheck shell=bash
# Sourced by test_pictures.sh and test_hdr_formats.sh, whose cases don't depend on each other: runs them on several private
# displays at once.
#
#   run_shards SCRIPT ARGS...   starts SCRIPT once per job. Each takes the next free case until none is left. Exits with the
#                               sum of the results. Returns in the started scripts, and when there is only one job.
#   my_case                     true when this process has to run the next case. Call it once per case, always in the same order.
#   finish_cases NAME           prints or passes on PASSED and FAILED and exits
#
# VKBASALT_TEST_JOBS: how many at once. Default: 6, or one by one with less than 12 CPU threads (CI).

SHARD_INDEX="${VKBASALT_TEST_SHARD:-0}" CASE_NUMBER=0

my_case() {
    CASE_NUMBER=$((CASE_NUMBER + 1))
    # Cases take between 0 and 40 seconds, so they are not dealt out beforehand. Only one process can create the folder.
    [ -z "${VKBASALT_TEST_SHARD:-}" ] || mkdir "$VKBASALT_TEST_SHARD_DIR/case$CASE_NUMBER" 2> /dev/null
}

finish_cases() { # NAME
    if [ -n "${VKBASALT_TEST_SHARD:-}" ]; then
        echo "$PASSED $FAILED" > "$VKBASALT_TEST_SHARD_DIR/$SHARD_INDEX"
    else
        _print_result "$1" "$PASSED" "$FAILED"
    fi
    [ "$FAILED" -eq 0 ]
    exit
}

_print_result() { # NAME PASSED FAILED
    echo ""
    if [ "$3" -gt 0 ]; then
        echo "❌ $1: $3 of $(($2 + $3)) failed"
    else
        echo "✅ $1: all $2 passed"
    fi
}

run_shards() { # NAME SCRIPT ARGS...
    [ -z "${VKBASALT_TEST_SHARD:-}" ] || return 0
    local name="$1" jobs="${VKBASALT_TEST_JOBS:-6}" i passed=0 failed=0 broken=0 p f
    shift
    [ -n "${VKBASALT_TEST_JOBS:-}" ] || [ "$(nproc)" -ge 12 ] || jobs=1
    [ "$jobs" -gt 1 ] && [ "${VKBASALT_TEST_VISIBLE:-0}" != 1 ] || return 0

    SHARD_PIDS=() SHARD_DIR="$(mktemp -d)"
    # The started scripts stop their own displays when they are told to end
    trap 'kill -TERM "${SHARD_PIDS[@]}" 2> /dev/null; wait "${SHARD_PIDS[@]}" 2> /dev/null; rm -rf "$SHARD_DIR"' EXIT
    trap 'exit 130' INT TERM
    echo "$name: $jobs displays at once"
    for ((i = 0; i < jobs; i++)); do
        VKBASALT_TEST_SHARD="$i" VKBASALT_TEST_SHARD_DIR="$SHARD_DIR" "$@" > "$SHARD_DIR/$i.log" 2>&1 &
        SHARD_PIDS+=($!)
    done
    for ((i = 0; i < jobs; i++)); do
        wait "${SHARD_PIDS[i]}"
        # A part that ended early must not look like a pass
        if ! read -r p f 2> /dev/null < "$SHARD_DIR/$i"; then
            broken=1
            echo "❌ Part $((i + 1)) of $jobs did not finish:"
            tail -20 "$SHARD_DIR/$i.log"
            continue
        fi
        passed=$((passed + p)) failed=$((failed + f))
        # Section titles repeat in every part, only the results count here
        grep -E -A8 '^❌' "$SHARD_DIR/$i.log" | grep -vE '^(=== |  \[OK\]|--$|  [a-z0-9]+ done$)'
    done
    SHARD_PIDS=()
    if [ "$broken" -eq 1 ]; then
        echo ""
        echo "❌ $name: incomplete, only $((passed + failed)) cases have a result, $failed of them failed"
        exit 1
    fi
    _print_result "$name" "$passed" "$failed"
    [ "$failed" -eq 0 ]
    exit
}
