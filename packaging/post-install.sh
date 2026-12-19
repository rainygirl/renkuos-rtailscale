#!/bin/sh
# Post-install script of the package (boot/post-install/rtailscale.sh).
#
# The launch job that starts the Tailscale service (data/launch/tailscale) is
# only read when launch_daemon starts, so right after "pkgman install" nothing
# would run the service until the next boot. This starts it now.
#
# package_daemon waits for this script, so everything here returns at once
# (apart from stopping a service that still runs, below: at most about 15 s).
# Where launch_daemon already knows the job (an update, or a package that was
# installed before a boot and whose script runs at that boot), the job is
# started through it: launch_daemon does nothing when it is already running.
# Otherwise tailscaled-service is started directly, detached. A second copy of
# it, or a daemon that already answers, makes it exit at once, so this can
# never lead to two daemons.
#
# Taildrop's receiver (taildrop-receive) has a launch job of its own and is
# started the same way.
#
# The tray icon's launch job is read at login, so the icon is put into the
# Deskbar here as well, if a Deskbar is running (as the job would: not when
# it was removed from its menu).

job=x-vnd.rainygirl-tailscaled
receive_job=x-vnd.rainygirl-taildrop-receive

# A service still running here is the previous version's: on an update from
# a revision without a pre-uninstall script nothing stopped it, and the old
# daemon would go on answering, so the new one would never start. Stop it
# the same way (this returns at once when nothing runs).
stop=$(CDPATH= cd -- "$(dirname -- "$0")/.." 2>/dev/null && pwd)/pre-uninstall/rtailscale.sh
[ -f "$stop" ] && sh "$stop" </dev/null >/dev/null 2>&1

tray() {
	for t in /boot/home/config/apps/RTailscaleTray /boot/system/apps/RTailscaleTray; do
		if [ -x "$t" ]; then
			"$t" --login </dev/null >/dev/null 2>&1 &
			return
		fi
	done
}

start_direct() {
	for d in /boot/home/config/bin /boot/system/bin; do
		if [ -x "$d/tailscaled-service" ]; then
			"$d/tailscaled-service" </dev/null >/dev/null 2>&1 &
			break
		fi
	done
}

# Taildrop's receiver, the same way; a second copy exits at once.
start_receiver() {
	if command -v launch_roster >/dev/null 2>&1 \
		&& launch_roster start "$receive_job" >/dev/null 2>&1; then
		return
	fi
	for d in /boot/home/config/bin /boot/system/bin; do
		if [ -x "$d/taildrop-receive" ]; then
			"$d/taildrop-receive" </dev/null >/dev/null 2>&1 &
			break
		fi
	done
}

# Whether a supervisor runs: tailscaled-service, or on 32-bit x86 the
# launcher it becomes.
service_runs() {
	ps 2>/dev/null | grep -v -F grep \
		| grep -q -e 'bin/tailscaled-service' -e 'bin/tailscale-haiku'
}

receiver_runs() {
	ps 2>/dev/null | grep -v -F grep | grep -q -e 'bin/taildrop-receive'
}

if command -v launch_roster >/dev/null 2>&1 \
	&& launch_roster start "$job" >/dev/null 2>&1; then
	# On an update the old package's pre-uninstall script has just stopped
	# the job; should launch_daemon not have noticed that yet, it takes the
	# start for a job that is still running and does nothing. Look again a
	# little later, in the background, and start the service directly then.
	(
		sleep 5
		service_runs || start_direct
		receiver_runs || start_receiver
	) </dev/null >/dev/null 2>&1 &
	tray
	exit 0
fi

start_direct
start_receiver
tray
exit 0
