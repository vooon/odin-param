#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# A session with the running service: ubusd, odin-paramd and the ubus
# command line. Usage: tests/e2e.sh <path to odin-paramd>
# Needs ubusd and ubus in PATH, and a user ubusd knows (root will do).

set -u
PARAMD=$1
HERE=$(cd "$(dirname "$0")" && pwd)
DIR=$(mktemp -d)
SOCK=$DIR/ubus.sock
STORE=$DIR/data/params.json
failures=0

cleanup() {
	kill $LISTEN_PID $PARAMD_PID $UBUSD_PID 2> /dev/null
	wait 2> /dev/null
	rm -rf "$DIR"
}
trap cleanup EXIT

fail() {
	echo "FAILED: $*"
	failures=$((failures + 1))
}

# call <method> <json>: the answer goes to $out, the exit status to $status
call() {
	out=$(ubus -s "$SOCK" call odin.param "$1" "$2" 2> /dev/null)
	status=$?
}

# expect_ok <what> <text the answer must contain>
expect() {
	[ "$status" -eq 0 ] || fail "$1: status $status"
	case "$out" in *"$2"*) ;; *) fail "$1: no '$2' in: $out" ;; esac
}

# refused <what> <exit status>. The command line exits with the ubus status
# negated: 254 is "invalid argument" (2), 252 is "not found" (4).
refused() {
	[ "$status" -eq "$2" ] || fail "$1: status $status, expected $2"
}

mkdir "$DIR/params.d"
cp "$HERE/data/wifi.json" "$DIR/params.d/"

ubusd -s "$SOCK" &
UBUSD_PID=$!
PARAMD_PID=
LISTEN_PID=
i=0
while [ ! -S "$SOCK" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done

"$PARAMD" -d "$DIR/params.d" -f "$STORE" -s "$SOCK" &
PARAMD_PID=$!
ubus -s "$SOCK" -t 10 wait_for odin.param || { echo "FAILED: the service did not appear"; exit 1; }

ubus -s "$SOCK" listen 'odin.param.WIFI_*' > "$DIR/events" &
LISTEN_PID=$!
sleep 0.5

call get '{"name":"WIFI_CHAN"}';                 expect "get default" '"value": 36'
                                                 expect "get default" '"default": true'
call set '{"name":"WIFI_CHAN","value":44}';      expect "set" '"changed": true'
call get '{"name":"WIFI_CHAN"}';                 expect "get after set" '"value": 44'
call set '{"name":"WIFI_CHAN","value":44}';      expect "set same" '"changed": false'
call set '{"name":"WIFI_CHAN","value":300}';     refused "out of range" 254
call set '{"name":"WIFI_MODE","value":9}';       refused "not an option" 254
call set '{"name":"WIFI_MODE","value":"x"}';     refused "wrong type" 254
call set '{"name":"NOPE","value":1}';            refused "unknown" 252
call get '{"name":"WIFI_CHAN","component":7}';   refused "other component" 252
call set '{"name":"WIFI_TXPWR","value":12.5}';   expect "set float" '"changed": true'
call set '{"name":"WIFI_SSID","value":"a b"}';   expect "set string" '"changed": true'
call set '{"name":"WIFI_PASS","value":"hush"}';  expect "set secret" '"changed": true'
call get '{"name":"WIFI_PASS"}';                 expect "secret marked" '"secret": true'
case "$out" in *hush*) fail "the secret is shown without reveal" ;; esac
call get '{"name":"WIFI_PASS","reveal":true}';   expect "secret revealed" '"value": "hush"'
call list '{}';                                  expect "list" '"name": "WIFI_TXPWR"'
case "$out" in *hush*) fail "list shows the secret" ;; esac
call list '{"reveal":true}';                     expect "list revealed" 'hush'
call list '{"component":7}';                     expect "list of an empty component" '"params": ['
call reset '{"name":"WIFI_CHAN"}';               expect "reset" '"changed": true'
call get '{"name":"WIFI_CHAN"}';                 expect "get after reset" '"value": 36'

sleep 0.5
grep -q '"odin.param.WIFI_CHAN": {.*"value":44' "$DIR/events" || fail "no event for the set"
grep -q '"odin.param.WIFI_CHAN": {.*"value":36' "$DIR/events" || fail "no event for the reset"
grep -q 'hush' "$DIR/events" && fail "an event shows the secret"
[ "$(wc -l < "$DIR/events")" -eq 5 ] || fail "expected 5 events, got: $(cat "$DIR/events")"

expected='{
  "version": 1,
  "components": {
    "1": {
      "WIFI_PASS": "hush",
      "WIFI_SSID": "a b",
      "WIFI_TXPWR": 12.5
    }
  }
}'
[ "$(cat "$STORE")" = "$expected" ] || fail "the store file is: $(cat "$STORE")"

# The values survive a restart of the service.
kill $PARAMD_PID; wait $PARAMD_PID 2> /dev/null
"$PARAMD" -d "$DIR/params.d" -f "$STORE" -s "$SOCK" &
PARAMD_PID=$!
ubus -s "$SOCK" -t 10 wait_for odin.param || fail "the service did not come back"
call get '{"name":"WIFI_SSID"}';                 expect "after restart" '"value": "a b"'

# The ucode client, if ucode with its ubus module is installed.
if command -v ucode > /dev/null 2>&1; then
	kill $LISTEN_PID 2> /dev/null
	ucode -L "$HERE/../ucode" -L "$HERE/data" "$HERE/e2e.uc" "$SOCK" || fail "the ucode client"

	# The command-line client.
	cli() { out=$(ucode "$HERE/../ucode/param" -S "$SOCK" "$@" 2>&1); status=$?; }
	cli set WIFI_CHAN 44;  expect "param set" ""
	cli get WIFI_CHAN;     expect "param get" "44"
	cli set WIFI_PASS "cli secret"; expect "param set of a string" ""
	cli;                   expect "param without arguments" "(secret)"
	cli -s list WIFI_PASS; expect "param -s list" '"cli secret"'
	cli set WIFI_CHAN 200; [ "$status" -eq 1 ] || fail "param set out of range: status $status"
	cli set WIFI_CHAN x;   [ "$status" -eq 1 ] || fail "param set of text to a number: status $status"
	cli get NO_SUCH;       [ "$status" -eq 1 ] || fail "param get of an unknown name: status $status"
	cli reset WIFI_CHAN WIFI_PASS; expect "param reset" ""
	cli get WIFI_CHAN;     expect "param get after reset" "36"
	cli bogus;             [ "$status" -eq 2 ] || fail "param with a wrong command: status $status"
else
	echo "end-to-end: no ucode, its client is not tested"
fi

if [ $failures -eq 0 ]; then
	echo "end-to-end: all checks passed"
else
	echo "end-to-end: $failures check(s) failed"
	exit 1
fi
