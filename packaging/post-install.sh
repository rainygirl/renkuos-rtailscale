#!/bin/sh
# Post-install script of the package (boot/post-install/rtailscale.sh).
#
# The launch job that starts the Tailscale service (data/launch/tailscale) is
# only read when launch_daemon starts, so right after "pkgman install" nothing
# would run the service until the next boot. This starts it now.
#
# package_daemon waits for this script, so everything here returns at once.
# Where launch_daemon already knows the job (an update, or a package that was
# installed before a boot and whose script runs at that boot), the job is
# started through it: launch_daemon does nothing when it is already running.
# Otherwise tailscaled-service is started directly, detached. A second copy of
# it, or a daemon that already answers, makes it exit at once, so this can
# never lead to two daemons.
#
# The tray icon's launch job is read at login, so the icon is put into the
# Deskbar here as well, if a Deskbar is running (as the job would: not when
# it was removed from its menu).

job=x-vnd.rainygirl-tailscaled

tray() {
	for t in /boot/home/config/apps/RTailscaleTray /boot/system/apps/RTailscaleTray; do
		if [ -x "$t" ]; then
			"$t" --login </dev/null >/dev/null 2>&1 &
			return
		fi
	done
}

if command -v launch_roster >/dev/null 2>&1 \
	&& launch_roster start "$job" >/dev/null 2>&1; then
	tray
	exit 0
fi

for d in /boot/home/config/bin /boot/system/bin; do
	if [ -x "$d/tailscaled-service" ]; then
		"$d/tailscaled-service" </dev/null >/dev/null 2>&1 &
		break
	fi
done
tray
exit 0
