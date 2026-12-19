#!/bin/sh
# Pre-uninstall script of the package (boot/pre-uninstall/rtailscale.sh).
#
# package_daemon runs it while the package's files are still there, before
# they go away: on "pkgman uninstall", and on an update, where the old
# package's script runs first and the new package's post-install script
# then starts the service again. Without it the old daemon kept running
# from files that were no longer in the package file system until the next
# boot, and an update did not start the new one (it found the old daemon
# answering).
#
# It stops the service the way it was started:
#  - the launch job, if launch_daemon knows it ("launch_roster stop" sends
#    the job SIGTERM and disables it; the new package's post-install script
#    enables and starts it again);
#  - the supervisor: the pid in the lock of tailscaled-service (64-bit), the
#    launcher.pid of tailscale-haiku (32-bit). Its trap stops the daemon;
#  - the daemon itself, by the pid the 32-bit launcher writes, or any team
#    running this package's tailscaled;
#  - Taildrop's receiver, taildrop-receive (its launch job, the pid in its
#    lock), and the "tailscale file get" it runs.
# Everything gets SIGTERM first and SIGKILL after a few seconds, so this
# returns within about 15 s whatever the daemon does. It never fails: a
# failing script would only be reported, and the files go away regardless.
#
# The tray icon is left alone: it stays in the Deskbar until the next login
# or until it is removed from its menu, and shows the service as stopped.

PATH=/bin:/boot/system/bin:$PATH
here=$(CDPATH= cd -- "$(dirname -- "$0")/../.." 2>/dev/null && pwd)
bin=$here/bin
job=x-vnd.rainygirl-tailscaled
receive_job=x-vnd.rainygirl-taildrop-receive
receive_lock=/tmp/taildrop-receive.lock
state_dir=/boot/home/config/settings/tailscale
lock=/tmp/tailscaled-service.lock

note() {
	echo "rtailscale pre-uninstall: $*" >&2
	[ -d "$state_dir" ] && echo "rtailscale pre-uninstall: $(date '+%Y-%m-%d %H:%M:%S') $*" \
		>>"$state_dir/uninstall.log" 2>/dev/null
}

is_pid() {
	case $1 in
		''|*[!0-9]*) return 1 ;;
	esac
	return 0
}

# The teams whose command line contains $1 (with "starts": begins with $2), from
# plain "ps", whose last columns are <team> <threads> <gid> <uid>. No awk:
# not every image has it.
teams_running() {
	if [ "$1" = starts ]; then
		mode=starts
		shift
	else
		mode=has
	fi
	pattern=$1
	ps 2>/dev/null | while IFS= read -r line; do
		case $mode in
			starts) case $line in "$pattern"*) ;; *) continue ;; esac ;;
			*) case $line in *"$pattern"*) ;; *) continue ;; esac ;;
		esac
		set -f
		set -- $line
		set +f
		[ $# -ge 5 ] || continue
		shift $(($# - 4))
		is_pid "$1" && echo "$1"
	done
}

# A pid file can outlive the team it names, and Haiku hands team ids out
# again: only a team whose command line has $2 in it is signalled.
team_is() {
	is_pid "$1" || return 1
	kill -0 "$1" 2>/dev/null || return 1
	for t in $(teams_running "$2"); do
		[ "$t" = "$1" ] && return 0
	done
	return 1
}

# Wait up to $1 seconds for all of the remaining arguments to be gone.
wait_gone() {
	secs=$1
	shift
	i=0
	while [ $i -lt "$secs" ]; do
		alive=0
		for p in "$@"; do
			kill -0 "$p" 2>/dev/null && alive=1
		done
		[ $alive = 0 ] && return 0
		sleep 1
		i=$((i + 1))
	done
	return 1
}

pids=
killed=0

# The launch job: launch_daemon sends SIGTERM to its team, the supervisor.
if command -v launch_roster >/dev/null 2>&1; then
	launch_roster stop "$job" >/dev/null 2>&1
	launch_roster stop "$receive_job" >/dev/null 2>&1
fi

# The 64-bit supervisor, tailscaled-service.
owner=$(cat "$lock/pid" 2>/dev/null)
if team_is "$owner" tailscaled-service; then
	kill -TERM "$owner" 2>/dev/null
	pids="$pids $owner"
fi

# The 32-bit launcher, tailscale-haiku, and the daemon it started.
launcher=$(sed -n 1p "$state_dir/launcher.pid" 2>/dev/null)
if team_is "$launcher" tailscale-haiku; then
	kill -TERM "$launcher" 2>/dev/null
	pids="$pids $launcher"
fi
daemon=$(sed -n 1p "$state_dir/tailscaled.pid" 2>/dev/null)
if team_is "$daemon" tailscaled; then
	pids="$pids $daemon"
fi

# The daemons this package's files run (started by hand, or by a
# supervisor that was itself killed). /bin is /boot/system/bin.
for t in $(teams_running starts "$bin/tailscaled "); do
	pids="$pids $t"
done
if [ "$bin" = /boot/system/bin ]; then
	for t in $(teams_running starts "/bin/tailscaled "); do
		pids="$pids $t"
	done
fi

receiver=$(cat "$receive_lock/pid" 2>/dev/null)
if team_is "$receiver" taildrop-receive; then
	kill -TERM "$receiver" 2>/dev/null
	pids="$pids $receiver"
fi
for t in $(teams_running "$bin/tailscale --socket=$state_dir/tailscaled.sock file get"); do
	kill -TERM "$t" 2>/dev/null
	pids="$pids $t"
done

[ -n "$pids" ] || exit 0

# The supervisors stop their daemon themselves; give them a moment, then
# ask every daemon still left directly.
if ! wait_gone 5 $pids; then
	for p in $pids; do
		kill -TERM "$p" 2>/dev/null
	done
	if ! wait_gone 8 $pids; then
		for p in $pids; do
			if kill -0 "$p" 2>/dev/null; then
				note "team $p did not stop on SIGTERM; killing it"
				kill -KILL "$p" 2>/dev/null
				killed=1
			fi
		done
		wait_gone 2 $pids
	fi
fi

# The 32-bit launcher shows the CLI's output with a "tail -f", which the
# launcher, stopped, leaves behind. ps cuts long command lines short (the
# file name did not fit), so only the start is matched.
for t in $(teams_running "tail -n +1 -f $state_dir/"); do
	kill -TERM "$t" 2>/dev/null
done

# A daemon killed with SIGKILL restores nothing, and neither does a
# supervisor killed before it could; --cleanup puts resolv.conf back and
# takes the TUN interface down, as tailscaled-service (and on 32-bit x86 the
# launcher) does after a daemon that died; only with no daemon left that
# owns them. The 32-bit runtime wants a single P.
if [ $killed = 1 ] && [ -x "$bin/tailscaled" ] \
	&& [ -z "$(teams_running "bin/tailscaled ")" ]; then
	GOMAXPROCS=1 GODEBUG=asyncpreemptoff=1 "$bin/tailscaled" --cleanup --tun=tun,userspace-networking \
		--socket="$state_dir/tailscaled.sock" --statedir="$state_dir" >/dev/null 2>&1 &
	cpid=$!
	wait_gone 10 $cpid || kill -KILL $cpid 2>/dev/null
fi
# The supervisor's and the receiver's locks, if they were killed before
# their traps could remove them.
for l in "$lock" "$receive_lock"; do
	owner=$(cat "$l/pid" 2>/dev/null)
	if [ -d "$l" ] && ! { is_pid "$owner" && kill -0 "$owner" 2>/dev/null; }; then
		rm -rf "$l"
	fi
done
note "stopped the Tailscale service"
exit 0
