#!/bin/sh
set -eu

# Started by the package's post-install script from package_daemon, whose
# PATH has no /bin: the daemon then finds no ifconfig and route, cannot
# create its TUN interface and falls back to userspace networking.
PATH=/bin:/boot/system/bin:${PATH:-}
export PATH

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
state_dir=${TS_STATE_DIR:-/boot/home/config/settings/tailscale}
socket=${TS_SOCKET:-$state_dir/tailscaled.sock}
state=${TS_STATE:-$state_dir/tailscaled.state}
ready_file=$state_dir/tailscaled.ready
pid_file=$state_dir/tailscaled.pid
log_file=${TS_LOG_FILE:-$state_dir/err.log}
startup_timeout=${TS_STARTUP_TIMEOUT:-60}
# The daemon asks for a TUN interface first ("tun": the first free tun/<n>),
# so every program reaches the tailnet through the system's own network
# stack and MagicDNS names resolve everywhere; where the image has no tunnel
# driver it falls back to userspace networking, and then only the proxies
# lead to the tailnet. "userspace-networking" alone never touches the system.
tun=${TS_TUN:-tun,userspace-networking}

# Disable Go's signal-based async preemption for every tailscale binary we
# launch. On the Haiku/386 Go runtime async preemption is BROKEN: the signal
# handler cannot read the correct interrupted register context, so it can never
# inject the preemption, and stop-the-world (e.g. GC during startup) then spins
# SIGURG forever - one core stuck ~99% in runtime.sighandler with the daemon
# wedged (profiled and confirmed). With asyncpreemptoff=1 there is no signal
# storm: a wedged attempt stays idle (cheap for the retry loop) and the startup
# success rate rises. See the "Haiku/386 Go netpoller / preemption" notes in
# AGENTS.md. Appended so a user-set GODEBUG is preserved.
export GODEBUG="${GODEBUG:+$GODEBUG,}asyncpreemptoff=1"

launcher_file=$state_dir/launcher.pid

mkdir -p "$state_dir"

# team_runs <id> <text>: whether team <id> is alive and its command line
# contains <text>. A pid file can outlive a reboot, and Haiku hands the same
# team ids out again: never stop a team just because an old file names it.
team_runs()
{
	case $1 in
		''|*[!0-9]*) return 1 ;;
	esac
	kill -0 "$1" 2>/dev/null || return 1
	ps 2>/dev/null | awk -v id="$1" -v text="$2" \
		'$(NF-3) == id && index($0, text) { found = 1 } END { exit !found }'
}

stop_pid()
{
	target_pid=$1
	case $target_pid in
		''|*[!0-9]*) return ;;
	esac
	if ! team_runs "$target_pid" tailscaled; then
		return
	fi
	kill "$target_pid" 2>/dev/null || true
	stop_tries=0
	while kill -0 "$target_pid" 2>/dev/null && [ "$stop_tries" -lt 5 ]; do
		sleep 1
		stop_tries=$((stop_tries + 1))
	done
	if kill -0 "$target_pid" 2>/dev/null; then
		echo "tailscaled pid $target_pid did not stop; terminating it" >&2
		kill -9 "$target_pid" 2>/dev/null || true
		sleep 1
	fi
}

# kill_all_tailscaled force-kills every lingering tailscaled AND tailscale (CLI)
# team.
#
# Haiku has NO pkill (the binary does not exist), and `ps ax` does not list
# these teams, so the usual `pkill tailscaled` is a silent no-op - leftover
# daemons/CLIs then pile up, spin CPU (a wedged team busy-loops one core), and
# hold the proxy ports. Instead, parse plain `ps` (which DOES show them) and kill
# each by its team id. In Haiku `ps` output the trailing columns are
# <team> <threads> <gid> <uid>, so the team id is the 4th field from the end
# (NF-3), even though the command text contains spaces. Match by the actual
# install directory ($script_dir) so this works wherever the binaries live
# (dist/haiku32 during development, ~/config/non-packaged/bin once installed).
# It matches the daemon ("<dir>/tailscaled ") and the CLI ("<dir>/tailscale --"),
# but NOT this launcher ("tailscale-haiku"), since a wedged `up`/`nc` spins just
# like a wedged daemon.
kill_all_tailscaled()
{
	kill_round=0
	while [ "$kill_round" -lt 5 ]; do
		kill_ids=$(ps 2>/dev/null \
			| grep -E "$script_dir/tailscaled |$script_dir/tailscale --" \
			| grep -v grep | awk '{print $(NF-3)}')
		[ -z "$kill_ids" ] && return
		for kill_id in $kill_ids; do
			case $kill_id in
				''|*[!0-9]*) continue ;;
			esac
			kill -9 "$kill_id" 2>/dev/null || true
		done
		sleep 1
		kill_round=$((kill_round + 1))
	done
}

# In TUN mode the daemon puts its own resolver into the system's resolv.conf,
# its routes into the routing table and, with an exit node, host routes for
# its own traffic. Stopped with SIGTERM it puts all of that back itself; a
# daemon killed with kill -9 (which this launcher does to one that wedged)
# restores nothing. "tailscaled --cleanup" does: it puts resolv.conf back,
# takes the interface down and removes the recorded host routes. Only ever
# run with no daemon alive. The runtime can wedge here as anywhere, so it
# gets 20 s.
cleanup_system() {
	GOMAXPROCS=1 GODEBUG=asyncpreemptoff=1 "$script_dir/tailscaled" --cleanup \
		--tun="$tun" --socket="$socket" --statedir="$state_dir" \
		>>"$state_dir/cleanup.log" 2>&1 &
	cleanup_pid=$!
	cleanup_waited=0
	while kill -0 "$cleanup_pid" 2>/dev/null && [ "$cleanup_waited" -lt 20 ]; do
		sleep 1
		cleanup_waited=$((cleanup_waited + 1))
	done
	if kill -0 "$cleanup_pid" 2>/dev/null; then
		kill -9 "$cleanup_pid" 2>/dev/null || true
	fi
	wait "$cleanup_pid" 2>/dev/null || true
}

# start_daemon <socks port> <http port>: start tailscaled in the background,
# its pid in daemon_pid and the pid file.
start_daemon() {
	# GOMAXPROCS=1 for the daemon too. On Haiku/386 the runtime's cross-M
	# wakeup is unreliable, and with the default (2 P here) startup wedges
	# constantly: on a freshly booted box, GOMAXPROCS=1 gives ready in ~1s,
	# Running, and a DERP connection within ~6s, where the default sits at
	# "connecting to derp-N" or a control TLS handshake forever with the CPU
	# idle. Single-P costs some parallelism but this hardware is a 1.33GHz
	# Atom anyway.
	#
	# The backend starts by itself with the saved preferences (earlier
	# versions deferred that to a "tailscale up" run by this launcher, which
	# overwrote preferences such as --ssh, an exit node or --accept-dns).
	# The readiness marker is written once it has started and the LocalAPI
	# has it.
	GOMAXPROCS=1 GODEBUG=asyncpreemptoff=1 TS_HAIKU_READY_FILE="$ready_file" \
		"$script_dir/tailscaled" \
		--tun="$tun" \
		--socket="$socket" \
		--state="$state" \
		--statedir="$state_dir" \
		--socks5-server=127.0.0.1:$1 \
		--outbound-http-proxy-listen=127.0.0.1:$2 >"$log_file" 2>&1 &
	daemon_pid=$!
	printf '%s\n' "$daemon_pid" > "$pid_file"
}

# stop_daemon_gracefully: SIGTERM, which in TUN mode restores resolv.conf and
# the routes; the daemon exits on its own within 5 s of it even if its
# shutdown gets stuck. SIGKILL only after that, and then --cleanup.
stop_daemon_gracefully() {
	[ -n "$daemon_pid" ] || return 0
	kill "$daemon_pid" 2>/dev/null || true
	graceful=0
	while kill -0 "$daemon_pid" 2>/dev/null && [ "$graceful" -lt 10 ]; do
		sleep 1
		graceful=$((graceful + 1))
	done
	if kill -0 "$daemon_pid" 2>/dev/null; then
		kill -9 "$daemon_pid" 2>/dev/null || true
		sleep 1
	fi
	daemon_pid=""
	kill_all_tailscaled
	cleanup_system
}

if [ "${1:-}" = stop ]; then
	# A launcher that is still watching the daemon would start it again: stop
	# it first (its trap stops its daemon too).
	launcher_pid=$(sed -n '1p' "$launcher_file" 2>/dev/null || true)
	case $launcher_pid in
		''|*[!0-9]*) ;;
		*)
			if [ "$launcher_pid" != $$ ] && team_runs "$launcher_pid" tailscale-haiku; then
				kill "$launcher_pid" 2>/dev/null || true
				sleep 2
			fi
			;;
	esac
	rm -f "$launcher_file"
	old_pid=$(sed -n '1p' "$pid_file" 2>/dev/null || true)
	if [ -n "$old_pid" ] && [ -S "$socket" ]; then
		stop_pid "$old_pid"
	else
		# Compatibility with an invalid/stale PID file or a daemon started by
		# an older launcher that did not yet create one.
		kill_all_tailscaled
	fi
	rm -f "$socket" "$ready_file" "$pid_file"
	cleanup_system
	exit 0
fi

# --- Supervision ------------------------------------------------------------
#
# Once the node has settled (Running, waiting for a sign-in, or disconnected
# on purpose), this launcher stays with it (TS_SUPERVISE=0 turns that off and
# just waits for the daemon, as before):
#
#  - a daemon that exits is started again; a launch whose node never gets
#    past Starting is tried again. The waits grow 5 s, 10 s, ... up to 5 minutes
#    while the failures come quickly, and after 5 of them in a row there is one
#    notification;
#  - the network is looked at every 5 s (the addresses of the interfaces that
#    are up and have a link, from ifconfig). This port's daemon does not
#    follow a change of address by itself, so once the network has settled on
#    an address other than the one the node came up with, the daemon is
#    restarted - unless the user disconnected (Stopped) or the node needs a
#    sign-in;
#  - a daemon whose LocalAPI does not answer 3 checks in a row (2 minutes
#    apart) is restarted.
#
# A restart runs this script again (exec), with the next wait in
# TS_SUPERVISE_DELAY and the count of quick failures in TS_SUPERVISE_QUICK.
supervise=${TS_SUPERVISE:-1}
net_poll=${TS_NET_POLL:-5}
net_settle=${TS_NET_SETTLE:-20}
health_interval=${TS_HEALTH_INTERVAL:-120}
backoff_max=${TS_BACKOFF_MAX:-300}

# One "name=address;" per interface that is up, has a link and an IPv4 address.
net_signature() {
	ifconfig 2>/dev/null | awk '
		function flush() {
			if (name != "" && addr != "" && up && link && name !~ /(^|\/)tun/ && name != "loop")
				printf "%s=%s;", name, addr
		}
		/^[^ \t]/ { flush(); name = $1; addr = ""; up = 0; link = 0; next }
		/inet addr:/ {
			a = $0; sub(/.*inet addr:[ \t]*/, "", a); sub(/[, \t].*/, "", a)
			if (a != "--" && a !~ /^127\./ && addr == "") addr = a
		}
		/MTU:/ { up = ($0 ~ / up( |$)/); link = ($0 ~ / link( |$)/) }
		END { flush() }'
}

# The last state the daemon switched to, from its log ("Switching ipn state
# Starting -> Running"); asking the CLI would risk its startup wedge.
logged_state() {
	grep -a "Switching ipn state" "$log_file" 2>/dev/null | tail -n 1 \
		| sed -n 's/.*-> \([A-Za-z]*\).*/\1/p'
}

# Whether the LocalAPI answers, with a time limit: the CLI under GOMAXPROCS=1
# (see run_tailscale_cli) and killed if it wedges.
daemon_answers() {
	GOMAXPROCS=1 GODEBUG=asyncpreemptoff=1 "$script_dir/tailscale" --socket="$socket" \
		status --json >/dev/null 2>&1 &
	probe_pid=$!
	waited=0
	while kill -0 "$probe_pid" 2>/dev/null && [ "$waited" -lt 15 ]; do
		sleep 1
		waited=$((waited + 1))
	done
	if kill -0 "$probe_pid" 2>/dev/null; then
		kill -9 "$probe_pid" 2>/dev/null || true
		return 1
	fi
	wait "$probe_pid"
}

# Stop the daemon and run this launcher again: $1 says why, $2 is 1 when it
# counts as a quick failure (then the wait grows), 0 for a deliberate restart.
restart_launcher() {
	echo "$1; starting again" >&2
	stop_daemon_gracefully
	kill_all_tailscaled
	daemon_pid=""
	rm -f "$socket" "$ready_file" "$pid_file"
	trap - EXIT INT TERM
	if [ "$2" = 1 ]; then
		quick=$((${TS_SUPERVISE_QUICK:-0} + 1))
		delay=${TS_SUPERVISE_DELAY:-0}
		if [ "$delay" -lt 5 ]; then delay=5; else delay=$((delay * 2)); fi
		[ "$delay" -gt "$backoff_max" ] && delay=$backoff_max
	else
		quick=0
		delay=1
	fi
	notified=${TS_SUPERVISE_NOTIFIED:-0}
	if [ "$quick" -ge 5 ] && [ "$notified" = 0 ]; then
		notified=1
		notify --type error --group "R Tailscale" --title "Tailscale" \
			--messageID tailscaled-service \
			"The Tailscale service keeps stopping. It is started again every few minutes; see ~/config/settings/tailscale/launcher.log." \
			>/dev/null 2>&1 || true
	fi
	TS_SUPERVISE_DELAY=$delay TS_SUPERVISE_QUICK=$quick TS_SUPERVISE_NOTIFIED=$notified \
		exec "$0"
}

# A launch that did not get the node Running: try again later, or give up as
# before when not supervising.
startup_failed() {
	echo "error: $1" >&2
	if [ "$supervise" = 0 ]; then
		exit 1
	fi
	restart_launcher "$1" 1
}

if [ "$supervise" != 0 ]; then
	# One launcher at a time: a second one (R Tailscale's "Start service", the
	# tray's) would stop this one's daemon, and the two would take turns.
	other=$(sed -n '1p' "$launcher_file" 2>/dev/null || true)
	case $other in
		''|*[!0-9]*) ;;
		*)
			if [ "$other" != $$ ] && team_runs "$other" tailscale-haiku; then
				echo "tailscale-haiku is already running (pid $other)"
				exit 0
			fi
			;;
	esac
	printf '%s\n' $$ > "$launcher_file"
	if [ "${TS_SUPERVISE_DELAY:-0}" -gt 0 ]; then
		echo "Waiting ${TS_SUPERVISE_DELAY}s before starting tailscaled again..."
		sleep "$TS_SUPERVISE_DELAY"
	fi
fi

# Never unlink the socket of a daemon that is still running. Doing so leaves
# the old process alive but unreachable and lets a second daemon contend for
# the proxy ports and state file.
old_pid=$(sed -n '1p' "$pid_file" 2>/dev/null || true)
if [ -n "$old_pid" ] && team_runs "$old_pid" tailscaled; then
	if [ ! -S "$socket" ]; then
		echo "error: pid file names a live process ($old_pid), but its LocalAPI socket is missing" >&2
		echo "run '$0 stop' before starting another daemon" >&2
		exit 1
	fi
	echo "Stopping previous tailscaled (pid $old_pid)..."
	stop_pid "$old_pid"
elif [ -z "$old_pid" ] && [ -S "$socket" ]; then
	echo "error: an existing tailscaled socket has no matching PID file: $socket" >&2
	echo "run '$0 stop' once to clean up an older daemon safely" >&2
	exit 1
fi
rm -f "$socket" "$ready_file" "$pid_file"
# A daemon of an earlier run that was killed may have left resolv.conf, the
# TUN interface and routes behind.
cleanup_system

# The experimental Haiku/386 Go runtime has a flaky scheduler that
# intermittently wedges one of the many goroutines spun up during startup
# (WireGuard, gVisor netstack, DERP). When that happens the backend never
# finishes initializing and the readiness marker is never written. A wedged
# process does not recover, but a fresh start usually gets past it, so we
# start the daemon under a bounded retry loop: give each attempt a short
# window to signal readiness and, if it wedges, kill it and try again.
attempt_timeout=${TS_ATTEMPT_TIMEOUT:-30}
max_attempts=${TS_MAX_ATTEMPTS:-8}
# Base proxy ports. On the Haiku/386 kernel a daemon that has already bound its
# SOCKS5/HTTP proxy ports and is then killed (because it wedged during startup)
# leaks those ports: they stay unavailable even though the process is gone. To
# keep the retry loop from failing with "address already in use", each attempt
# uses a fresh pair of ports. The attempt that succeeds prints the ports it
# actually bound.
base_socks=${TS_SOCKS5_PORT:-1055}
base_http=${TS_HTTP_PORT:-1056}
socks_port=$base_socks
http_port=$base_http

daemon_pid=""
# Ensure a wedged/lingering daemon is always cleaned up on exit or interrupt.
trap 'trap - EXIT INT TERM; stop_daemon_gracefully; rm -f "$socket" "$ready_file" "$pid_file"; exit 130' INT TERM
trap 'if [ -n "$daemon_pid" ]; then stop_daemon_gracefully; fi; rm -f "$socket" "$ready_file" "$pid_file"' EXIT

ready=0
attempt=1
while [ "$attempt" -le "$max_attempts" ]; do
	rm -f "$socket" "$ready_file"
	# Send the daemon's output to a log file rather than the terminal. On the
	# Haiku/386 runtime a regular file is a reliable, non-wedging destination
	# for the daemon's log writes, and it preserves the successful attempt's
	# log for inspection.
	socks_port=$((base_socks + (attempt - 1) * 2))
	http_port=$((base_http + (attempt - 1) * 2))
	: > "$log_file"
	start_daemon "$socks_port" "$http_port"
	echo "Starting tailscaled (attempt ${attempt}/${max_attempts}, pid $daemon_pid, socks=$socks_port http=$http_port)..."

	tries=0
	while [ "$tries" -lt "$attempt_timeout" ]; do
		if ! kill -0 "$daemon_pid" 2>/dev/null; then
			echo "tailscaled exited during startup; retrying..." >&2
			break
		fi
		if [ -f "$ready_file" ] && [ -S "$socket" ]; then
			ready=1
			break
		fi
		sleep 1
		tries=$((tries + 1))
	done

	if [ "$ready" -eq 1 ]; then
		break
	fi

	# This attempt wedged or exited. Kill it and try a fresh start. Give the
	# OS a moment to release the SOCKS5/HTTP proxy ports before retrying so the
	# next attempt does not fail with "address already in use".
	echo "LocalAPI not ready after ${tries}s (Haiku startup wedge); restarting tailscaled..." >&2
	kill "$daemon_pid" 2>/dev/null || true
	sleep 1
	kill -9 "$daemon_pid" 2>/dev/null || true
	kill_all_tailscaled
	daemon_pid=""
	cleanup_system
	sleep 3
	attempt=$((attempt + 1))
done

if [ "$ready" -ne 1 ]; then
	echo "The Haiku/386 runtime wedged on every startup attempt." >&2
	startup_failed "tailscaled LocalAPI did not become ready after $max_attempts attempts"
fi

echo "LocalAPI is ready: $socket"

# The tailscale CLI runs on the same flaky Haiku/386 runtime as the daemon and
# wedges during startup at a similar rate. Unlike the daemon it has no
# readiness marker, so detect a successful start by watching for output: once
# the CLI gets past the startup wedge it dials the LocalAPI and prints progress
# within a couple of seconds. If an attempt produces no output within the grace
# period it has wedged; kill it and retry. An attempt that starts producing
# output is left alone to run to completion (e.g. `up` blocking on the auth
# URL). Output streams to the terminal via tee.
# The tailscale CLI is run with GOMAXPROCS=1 below. On Haiku/386 it otherwise
# wedges during startup nearly every time (0/15 measured for `tailscale version`,
# which does no I/O) because cross-M wakeup is unreliable and a short-lived
# process never recovers; with a single P it is 12/12. It must be set in the
# environment, since the runtime fixes the P count before main runs. The daemon
# is intentionally left at the default - it needs the parallelism.
cli_grace=${TS_CLI_GRACE:-8}
cli_attempts=${TS_CLI_ATTEMPTS:-15}
run_tailscale_cli() {
	cli_ok=0
	k=1
	while [ "$k" -le "$cli_attempts" ]; do
		cli_out=$state_dir/tailscale-cli.out
		: > "$cli_out"
		GOMAXPROCS=1 GODEBUG=asyncpreemptoff=1 "$script_dir/tailscale" --socket="$socket" "$@" >"$cli_out" 2>&1 &
		cli_pid=$!
		g=0
		while [ "$g" -lt "$cli_grace" ]; do
			if ! kill -0 "$cli_pid" 2>/dev/null; then
				break # process finished within the grace window
			fi
			if [ -s "$cli_out" ]; then
				break # produced output: past the startup wedge
			fi
			sleep 1
			g=$((g + 1))
		done
		if [ -s "$cli_out" ] || ! kill -0 "$cli_pid" 2>/dev/null; then
			# Past the wedge (or already done). Stream output and wait for it.
			tail -n +1 -f "$cli_out" 2>/dev/null &
			tail_pid=$!
			wait "$cli_pid" 2>/dev/null || true
			sleep 1
			kill "$tail_pid" 2>/dev/null || true
			cli_ok=1
			return 0
		fi
		echo "tailscale CLI wedged on startup (attempt ${k}/${cli_attempts}); retrying..." >&2
		kill -9 "$cli_pid" 2>/dev/null || true
		sleep 1
		k=$((k + 1))
	done
	echo "error: tailscale CLI wedged on every attempt" >&2
	return 1
}

# run_up retries `tailscale up` until the backend actually starts. Unlike other
# CLI calls, `up` can get past its own startup wedge (it prints the initial
# LocalAPI status) and THEN wedge the daemon's backend Start goroutine, so
# "produced output" is not enough. Watch the daemon log for "Switching ipn
# state" (proof Start ran); if it does not appear, kill this up and retry.
# count_log counts matching lines in the daemon log.
#
# Do NOT write this as `$(grep -c ... || echo 0)`. grep -c already prints 0 when
# nothing matches, and it exits 1 at the same time, so the `|| echo 0` appended a
# second line: the value became "0\n0" and every `[ "$n" -gt "$m" ]` test failed
# with "integer expression expected". The visible effect was that run_up never
# recognised a backend that had started - it killed a perfectly healthy `up` and
# retried, over and over, while the node was already Running.
count_log() {
	# grep -c prints the count ("0") AND exits 1 when there are no matches.
	# Under `set -e` that non-zero status exits the whole launcher mid-run - the
	# EXIT trap then kills the daemon and removes its socket, and the now
	# socketless daemon spins a core (this was the "CPU spike / never reaches
	# Running" on a fresh boot, where the first count_log always matches nothing).
	# `|| n=0` swallows the status without appending a second line of output the
	# way the old `|| echo 0` did (grep already printed the correct "0").
	n=$(grep -ac "$1" "$log_file" 2>/dev/null) || n=0
	case $n in
		''|*[!0-9]*) n=0 ;;
	esac
	printf '%s\n' "$n"
}

run_up() {
	up_attempts=${TS_UP_ATTEMPTS:-15}
	j=1
	while [ "$j" -le "$up_attempts" ]; do
		before=$(count_log "control: doLogin\|Switching ipn state")
		GOMAXPROCS=1 GODEBUG=asyncpreemptoff=1 "$script_dir/tailscale" --socket="$socket" up "$@" \
			>"$state_dir/tailscale-cli.out" 2>&1 &
		up_pid=$!
		w=0
		started=0
		# Give each attempt up to ~40s to make the backend start. "Started"
		# means the backend's control/login machinery began (doLogin) or the ipn
		# state changed - i.e. Start() ran and did not wedge. TLS/login may then
		# take a while; that is fine, we hand off to the running up.
		#
		# Reaching Starting is NOT enough, see wait_for_running below: the
		# backend often gets that far and then never reaches Running, and in that
		# state nothing works - `tailscale nc`, and therefore ssh through the
		# tailnet, fails every time.
		while [ "$w" -lt 40 ]; do
			# Already Running is the strongest possible evidence; take it
			# immediately so a healthy `up` is never killed.
			if grep -aq -- "-> Running" "$log_file" 2>/dev/null; then
				started=1
				break
			fi
			now=$(count_log "control: doLogin\|Switching ipn state")
			if [ "$now" -gt "$before" ]; then
				started=1
				break
			fi
			# If up exited on its own (e.g. printed an auth URL and returned, or
			# errored), stop waiting and surface its output.
			kill -0 "$up_pid" 2>/dev/null || break
			sleep 1
			w=$((w + 1))
		done
		if [ "$started" -eq 1 ]; then
			# Backend is starting. Stream up's output (auth URL etc.) and let it
			# run to completion.
			tail -n +1 -f "$state_dir/tailscale-cli.out" 2>/dev/null &
			up_tail=$!
			wait "$up_pid" 2>/dev/null || true
			sleep 1
			kill "$up_tail" 2>/dev/null || true
			return 0
		fi
		# up wedged the backend (or itself). Kill just the CLI teams (NOT the
		# daemon) so a wedged up stops spinning, then retry.
		echo "tailscale up did not start the backend (attempt ${j}/${up_attempts}); retrying..." >&2
		kill -9 "$up_pid" 2>/dev/null || true
		for cli_id in $(ps 2>/dev/null | grep "$script_dir/tailscale --" \
			| grep -v grep | awk '{print $(NF-3)}'); do
			case $cli_id in ''|*[!0-9]*) continue ;; esac
			kill -9 "$cli_id" 2>/dev/null || true
		done
		sleep 2
		j=$((j + 1))
	done
	echo "error: tailscale up could not start the backend after $up_attempts attempts" >&2
	return 1
}

# wait_for_running waits for the node to actually reach the Running state.
#
# Measured on hardware: a start either reaches Running in about 4-6s or never
# does, and the difference decides everything downstream - when Running is
# reached, ssh through the tailnet works; when the backend stops at Starting,
# every `tailscale nc` fails. About one start in three used to stop at Starting,
# and the launcher declared success anyway, which is why "tailscale is up" was
# not a reliable statement.
wait_for_running() {
	w=0
	while [ "$w" -lt "${TS_RUNNING_TIMEOUT:-30}" ]; do
		if grep -aq -- "-> Running" "$log_file" 2>/dev/null; then
			return 0
		fi
		sleep 2
		w=$((w + 2))
	done
	return 1
}

# The backend starts by itself (see start_daemon) and settles in Running, in
# NeedsLogin or NeedsMachineAuth (signing in is done from R Tailscale or with
# "tailscale up", which no longer happens here), or in Stopped (disconnected
# on purpose). One that stalls at Starting is restarted: the stall is inside
# the daemon's own start path, so nothing short of a restart helps. Measured
# on hardware: a start either reaches Running in about 4-6s or never does.
wait_for_settled() {
	w=0
	while [ "$w" -lt "${TS_RUNNING_TIMEOUT:-60}" ]; do
		case $(logged_state) in
			Running|NeedsLogin|NeedsMachineAuth|Stopped) return 0 ;;
		esac
		kill -0 "$daemon_pid" 2>/dev/null || return 1
		sleep 2
		w=$((w + 2))
	done
	return 1
}

cycles=${TS_START_CYCLES:-5}
cycle=1
settled=0
while [ "$cycle" -le "$cycles" ]; do
	if [ "$cycle" -eq 1 ] && [ -n "${TS_AUTH_KEY:-}" ]; then
		run_up --auth-key="$TS_AUTH_KEY"
	fi
	if wait_for_settled; then
		settled=1
		break
	fi
	echo "backend did not get past Starting (cycle ${cycle}/${cycles}); restarting tailscaled..." >&2
	stop_daemon_gracefully
	sleep 3
	rm -f "$socket" "$ready_file"
	: > "$log_file"
	start_daemon "$socks_port" "$http_port"
	tries=0
	while [ "$tries" -lt "$attempt_timeout" ]; do
		[ -f "$ready_file" ] && [ -S "$socket" ] && break
		kill -0 "$daemon_pid" 2>/dev/null || break
		sleep 1
		tries=$((tries + 1))
	done
	cycle=$((cycle + 1))
done

if [ "$settled" -ne 1 ]; then
	echo "Nothing that goes through the tailnet will work; see $log_file." >&2
	startup_failed "the node never got past Starting after $cycles cycles"
fi

# Launchers before revision 6 of the package ran "tailscale up
# --accept-dns=false" at every start, which userspace networking needed. With
# a TUN interface MagicDNS works system-wide, so a node signed in through
# such a launcher gets the default back, once.
dns_marker=$state_dir/x86-accept-dns-restored
if [ ! -f "$dns_marker" ] && [ "$(logged_state)" != NeedsLogin ]; then
	if run_tailscale_cli set --accept-dns=true; then
		: > "$dns_marker"
	fi
elif [ ! -f "$dns_marker" ]; then
	# Signed out: whoever signs in next gets the default anyway.
	: > "$dns_marker"
fi

state_now=$(logged_state)
case $state_now in
	NeedsLogin|NeedsMachineAuth)
		echo "Tailscale is not signed in: sign in from R Tailscale, or run \"tailscale up\"." ;;
	Stopped)
		echo "Tailscale is disconnected (tailscale up connects it)." ;;
esac
echo "Tailscale is ${state_now}."
echo "SOCKS5 proxy: 127.0.0.1:$socks_port"
echo "HTTP proxy:   127.0.0.1:$http_port"
echo "Leave this terminal open; press Ctrl+C to stop tailscaled."

if [ "$supervise" = 0 ]; then
	wait "$daemon_pid"
	exit
fi

started=$(date +%s)
up_net=$(net_signature)
net=$up_net
changed=0
silent=0
checked=$started
while kill -0 "$daemon_pid" 2>/dev/null; do
	sleep "$net_poll"
	now=$(date +%s)
	current=$(net_signature)
	if [ "$current" != "$net" ]; then
		net=$current
		changed=$now
		echo "network changed"
	fi
	# Settled on a new address: the daemon's sockets belong to the old one.
	if [ "$changed" -gt 0 ] && [ $((now - changed)) -ge "$net_settle" ]; then
		changed=0
		if [ -n "$net" ] && [ "$net" != "$up_net" ]; then
			case $(logged_state) in
				Stopped|NeedsLogin|NeedsMachineAuth) up_net=$net ;; # the user's choice
				*) restart_launcher "the network changed" 0 ;;
			esac
		fi
	fi
	if [ $((now - checked)) -ge "$health_interval" ]; then
		checked=$now
		if daemon_answers; then
			silent=0
		else
			silent=$((silent + 1))
			[ "$silent" -ge 3 ] && restart_launcher "tailscaled stopped answering" 0
		fi
	fi
done

status=0
wait "$daemon_pid" 2>/dev/null || status=$?
daemon_pid=""
ran=$(($(date +%s) - started))
if [ "$ran" -ge "$backoff_max" ]; then
	# It had been running fine for a while: start again at once.
	restart_launcher "tailscaled exited (status $status) after ${ran}s" 0
fi
restart_launcher "tailscaled exited (status $status) after ${ran}s" 1
