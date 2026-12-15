#!/bin/sh
# Runs packaging/tailscaled-service on any POSIX host against stand-ins for
# tailscaled, tailscale and ifconfig, and replays what happens on a laptop:
# the daemon crashing, Wi-Fi going away and coming back with a new address,
# a node stuck after that, the user's own disconnect, a hung daemon.
#
#   sh tests/service-test.sh
set -u
here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/ts-service-test.XXXXXX")
trap 'kill $service 2>/dev/null; sleep 1; rm -rf "$work"' EXIT
mkdir -p "$work/bin" "$work/fake" "$work/state"
cp "$here/packaging/tailscaled-service" "$work/bin/"

# tailscaled: counts its starts, runs until told to stop; "crash" makes the
# next one exit at once.
cat >"$work/bin/tailscaled" <<'X'
#!/bin/sh
f=FAKE
case "$*" in *--cleanup*) echo cleanup >>$f/events; exit 0 ;; esac
echo start >>$f/events
# $f/crash holds how many starts in a row fail at once.
n=$(cat $f/crash 2>/dev/null || echo 0)
if [ "$n" -gt 0 ]; then echo $((n - 1)) >$f/crash; echo crash >>$f/events; exit 3; fi
echo $$ >$f/pid
trap 'echo term >>$f/events; exit 0' TERM
while :; do sleep 1; done
X
# tailscale: "status --json" answers with $FAKE/backend, or hangs on "hang".
cat >"$work/bin/tailscale" <<'X'
#!/bin/sh
f=FAKE
case "$*" in
*"version --daemon"*) exit 1 ;;
*"status --json"*)
	b=$(cat $f/backend)
	[ "$b" = hang ] && { sleep 30; exit 1; }
	[ "$b" = down ] && exit 1
	printf '{\n  "Version": "1.102.0",\n  "BackendState": "%s",\n  "Self": {}\n}\n' "$b" ;;
esac
X
cat >"$work/fake/ifconfig" <<'X'
#!/bin/sh
cat FAKE/ifconfig.txt
X
cat >"$work/fake/notify" <<'X'
#!/bin/sh
echo notify >>FAKE/events
X
for f in bin/tailscaled bin/tailscale fake/ifconfig fake/notify; do
	sed -i.bak "s#FAKE#$work/fake#g" "$work/$f" && rm -f "$work/$f.bak"
	chmod +x "$work/$f"
done
chmod +x "$work/bin/tailscaled-service"

wifi() {
	cat >"$work/fake/ifconfig.txt" <<X
loop	Hardware type: Local Loopback, Address: none
	inet addr: 127.0.0.1, Mask: 255.0.0.0
	MTU: 65536, Metric: 0, up loopback link

/dev/net/wifi/0
	Hardware type: Ethernet, Address: 00:00:00:00:00:01
	inet addr: $1, Bcast: 192.0.2.255, Mask: 255.255.255.0
	MTU: 1500, Metric: 0, up broadcast $2 auto-configured

tun/0
	inet addr: 100.64.0.$3, Mask: 255.192.0.0
	MTU: 1280, Metric: 0, up link
X
}
count() { grep -c "^$1\$" "$work/fake/events" 2>/dev/null || true; }
failures=0
expect() {
	if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: expected $2, got $3"; failures=$((failures + 1)); fi
}

wifi 192.0.2.5 link 1
echo Running >"$work/fake/backend"
: >"$work/fake/events"
PATH="$work/fake:$PATH" TS_STATE_DIR="$work/state" TS_LOCK_DIR="$work/lock" TS_NET_POLL=1 TS_NET_SETTLE=2 \
	TS_HEALTH_INTERVAL=2 TS_BACKOFF_MAX=8 "$work/bin/tailscaled-service" &
service=$!
sleep 3
expect "started once" 1 "$(count start)"

# A second copy (the launch job and the post-install script at once, or the
# "Start service" button) leaves at once, without a second daemon.
PATH="$work/fake:$PATH" TS_STATE_DIR="$work/state" TS_LOCK_DIR="$work/lock" \
	"$work/bin/tailscaled-service"
expect "second copy exits" 0 $?
sleep 1
expect "no second daemon" 1 "$(count start)"

# Only the tailnet's own interface changes: not a network change.
wifi 192.0.2.5 link 7
sleep 4
expect "tun address change ignored" 1 "$(count start)"

# Wi-Fi goes away (no link) and comes back with another address; the daemon
# follows it by itself (Running): nothing to do.
wifi 192.0.2.5 "" 7
sleep 2
wifi 192.0.2.9 link 7
sleep 5
expect "running node left alone after a change" 1 "$(count start)"

# The same, but the node stays Starting: restarted.
echo Starting >"$work/fake/backend"
wifi 192.0.2.12 link 7
sleep 6
expect "stuck node restarted after a change" 2 "$(count start)"
echo Running >"$work/fake/backend"

# The user disconnected (Stopped): a network change does not undo that.
echo Stopped >"$work/fake/backend"
wifi 192.0.2.13 link 7
sleep 5
expect "disconnected node left alone" 2 "$(count start)"
echo Running >"$work/fake/backend"

# A daemon that stops answering is restarted after 3 health checks (each
# waits 10 s for an answer).
echo hang >"$work/fake/backend"
sleep 42
echo Running >"$work/fake/backend"
expect "hung daemon restarted" 3 "$(count start)"

# Crashes: the running daemon dies, then 6 starts in a row fail at once.
# Started again each time with growing waits (5, 10, then the 8 s cap
# here), and one notification after 5 quick failures.
n=$(count start)
echo 6 >"$work/fake/crash"
kill -KILL "$(cat "$work/fake/pid")"
sleep 70
expect "restarted after each crash" $((n + 7)) "$(count start)"
expect "one notification" 1 "$(count notify)"

# SIGTERM stops both.
terms=$(count term)
kill -TERM $service
sleep 3
kill -0 $service 2>/dev/null && alive=yes || alive=no
expect "stopped by SIGTERM" no $alive
expect "daemon got SIGTERM" $((terms + 1)) "$(count term)"

[ $failures = 0 ] && echo "service-test: all passed" || echo "service-test: $failures failed"
exit $failures
