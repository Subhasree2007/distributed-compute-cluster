#!/bin/sh
# Tests UDP discovery (Section 2C) on one machine. Run from the repo root:
#   sh tests/m3/test_discovery.sh
PORT=19999
TMP=$(mktemp -d)
RESP_PID=""
cleanup() { [ -n "$RESP_PID" ] && kill "$RESP_PID" 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT

gcc -Wall -Wextra -Icommon tests/m3/fake_responder.c -o "$TMP/resp" || exit 1
gcc -Wall -Wextra -Icommon tests/m3/discovery_probe.c common/discovery.c -o "$TMP/probe" || exit 1

fail=0
check() {  # name, condition-result
  if [ "$2" = 0 ]; then echo "  ok   $1"; else echo "  FAIL $1"; fail=1; fi
}
start_resp() { "$TMP/resp" "$@" >"$TMP/resp.log" 2>&1 & RESP_PID=$!; sleep 0.5; }
stop_resp()  { kill "$RESP_PID" 2>/dev/null; wait "$RESP_PID" 2>/dev/null; RESP_PID=""; }
ms_of()      { echo "$1" | awk '{print $NF}'; }

echo "1. no responder -> gives up after ~6 s"
out=$("$TMP/probe" $PORT); ms=$(ms_of "$out")
case "$out" in notfound*) check "reports notfound" 0;; *) check "reports notfound" 1;; esac
[ "$ms" -ge 5800 ] && [ "$ms" -le 6600 ]; check "took ~6 s (got ${ms} ms)" $?

echo "2. responder up -> found fast"
start_resp $PORT 8080
out=$("$TMP/probe" $PORT); ms=$(ms_of "$out")
case "$out" in found*" 8080 "*) check "found tcp port 8080" 0;; *) check "found tcp port 8080" 1;; esac
[ "$ms" -lt 500 ]; check "fast (got ${ms} ms)" $?
stop_resp

echo "3. responder silent for 3 s -> found on 3rd attempt (~4 s)"
start_resp $PORT 8080 3000
out=$("$TMP/probe" $PORT); ms=$(ms_of "$out")
case "$out" in found*) check "found after retries" 0;; *) check "found after retries" 1;; esac
[ "$ms" -ge 3800 ] && [ "$ms" -le 4600 ]; check "took ~4 s (got ${ms} ms)" $?
stop_resp

echo "4. responder on a different discovery port -> not found"
start_resp $((PORT+1)) 8080
out=$("$TMP/probe" $PORT)
case "$out" in notfound*) check "teams do not hear each other" 0;; *) check "teams do not hear each other" 1;; esac
stop_resp

[ $fail = 0 ] && echo "ALL PASSED" || echo "SOME FAILED"
exit $fail