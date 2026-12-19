#!/bin/sh
# make-hpkg.sh - turn dist/<arch>/ into an installable package.
#
#   tools/make-hpkg.sh              # this machine's architecture (on RenkuOS)
#   tools/make-hpkg.sh arm64        # arm64 | x86_64 | x86_gcc2
#
# On RenkuOS/Haiku it uses the system's rc, xres and package. Anywhere else it
# uses the Linux builds of them in the arm64 RenkuOS build tree inside a local
# Docker container (as gui/tray/cross-build.sh does). The package only holds
# files, so either can make the package of any architecture.
#
# Expects, in dist/<arch>/:
#   tailscale tailscaled                 from ./build.sh <arch>
#   RTailscale                           from gui/ (make, or tools/cross-build.sh)
#   RTailscaleTray                       from gui/tray/cross-build.sh <arch>
# and for x86_gcc2 (32-bit), in dist/x86_gcc2/:
#   tailscale tailscaled                 from i386/install.sh
#   RTailscale                           from gui/tools/cross-build.sh x86
#   RTailscaleTray                       from gui/tray/cross-build.sh x86_gcc2 (gcc2:
#                                        Deskbar there only loads gcc2 add-ons)
# The service scripts come from this checkout: packaging/tailscaled-service,
# and for x86_gcc2 packaging/tailscaled-service-x86 and i386/scripts/run-native.sh
# (installed as tailscale-haiku); and on every architecture
# packaging/taildrop-receive, Taildrop's receiving end.
#
# Writes dist/renkuos_rtailscale-<version>-<revision>-<arch>.hpkg; the 32-bit
# package is renkuos_rtailscale_x86, as R Tailscale there is built with the
# secondary (x86) toolchain of the hybrid.
#
#   REVISION   package revision (default 1)
#   PACKAGER   packager field (default "RENKU <renku@localhost>")
#   VENDOR     vendor field; it has to be the vendor of the repository the
#              package goes into (default "RENKU")
#   ARM64_CONTAINER, ARM64_GENERATED   for the Docker route (default
#              haiku-builder, /root/renku-arm64-work/generated.arm64)
set -eu

VERSION=1.102.0
REVISION=${REVISION:-1}
ARM64_CONTAINER=${ARM64_CONTAINER:-haiku-builder}
ARM64_GENERATED=${ARM64_GENERATED:-/root/renku-arm64-work/generated.arm64}

die() { echo "error: $*" >&2; exit 1; }

here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ "$(uname -s)" = Haiku ]; then
	native=1
else
	native=0
	docker exec "$ARM64_CONTAINER" true 2>/dev/null \
		|| die "not on RenkuOS/Haiku, and container $ARM64_CONTAINER is not running"
fi

if [ $# -ge 1 ]; then
	arch=$1
else
	[ $native = 1 ] || die "pass the architecture: arm64, x86_64 or x86_gcc2"
	case $(uname -m) in
		aarch64|arm64) arch=arm64 ;;
		x86_64) arch=x86_64 ;;
		*) die "unsupported machine $(uname -m): pass arm64, x86_64 or x86_gcc2" ;;
	esac
fi
dist=$here/dist/$arch
name=renkuos_rtailscale
requires=haiku
extra_provides=
vendor=${VENDOR:-RENKU}
case $arch in
	arm64|x86_64) files="tailscale tailscaled RTailscale RTailscaleTray" ;;
	x86_gcc2)
		name=renkuos_rtailscale_x86
		requires="haiku
	haiku_x86"
		extra_provides="	cmd:tailscale_haiku = $VERSION"
		files="tailscale tailscaled RTailscale RTailscaleTray"
		;;
	*) die "unknown architecture $arch: arm64, x86_64 or x86_gcc2" ;;
esac
for f in $files; do
	[ -f "$dist/$f" ] || die "missing $dist/$f (see the header of this script)"
done

stage=$here/dist/.stage-$arch
rm -rf "$stage"
mkdir -p "$stage/bin" "$stage/apps" "$stage/data/launch" "$stage/data/user_launch" \
	"$stage/boot/post-install" "$stage/boot/pre-uninstall" \
	"$stage/data/deskbar/menu/Applications" \
	"$stage/documentation/packages/$name"

install -m 0755 "$dist/tailscale" "$dist/tailscaled" "$stage/bin/"
install -m 0755 "$here/packaging/taildrop-receive" "$stage/bin/taildrop-receive"
mkdir -p "$stage/data/rtailscale"
install -m 0644 "$here/packaging/taildrop-icon.png" "$stage/data/rtailscale/taildrop-icon.png"
if [ "$arch" = x86_gcc2 ]; then
	install -m 0755 "$here/i386/scripts/run-native.sh" "$stage/bin/tailscale-haiku"
	install -m 0755 "$here/packaging/tailscaled-service-x86" "$stage/bin/tailscaled-service"
else
	install -m 0755 "$here/packaging/tailscaled-service" "$stage/bin/tailscaled-service"
fi

# The cross-built programs may have no resources yet.
install -m 0755 "$dist/RTailscale" "$stage/apps/RTailscale"
install -m 0755 "$dist/RTailscaleTray" "$stage/apps/RTailscaleTray"
if [ $native = 1 ]; then
	rc -o "$stage/RTailscale.rsrc" "$here/gui/RTailscale.rdef"
	xres -o "$stage/apps/RTailscale" "$stage/RTailscale.rsrc"
	rc -o "$stage/RTailscaleTray.rsrc" "$here/gui/tray/RTailscaleTray.rdef"
	xres -o "$stage/apps/RTailscaleTray" "$stage/RTailscaleTray.rsrc"
	rm -f "$stage"/*.rsrc
	mimeset -f "$stage/apps/RTailscale" "$stage/apps/RTailscaleTray"
else
	COPYFILE_DISABLE=1 tar --no-xattrs -cf - -C "$here/gui" RTailscale.rdef tray/RTailscaleTray.rdef \
		-C "$stage" apps/RTailscale apps/RTailscaleTray \
		| docker exec -i "$ARM64_CONTAINER" sh -c "
			set -e
			W=/tmp/rtailscale-res-\$\$; mkdir -p \$W && cd \$W && tar xf -
			T=$ARM64_GENERATED/objects/linux/arm64/release/tools
			RC=\$T/rc/rc; [ -x \$RC ] || RC=\$T/rc
			export LD_LIBRARY_PATH=$ARM64_GENERATED/objects/linux/lib
			\$RC -o app.rsrc RTailscale.rdef >&2
			\$T/xres -o apps/RTailscale app.rsrc >&2
			\$RC -o tray.rsrc tray/RTailscaleTray.rdef >&2
			\$T/xres -o apps/RTailscaleTray tray.rsrc >&2
			tar cf - apps; cd /; rm -rf \$W" \
		| tar xf - -C "$stage"
	chmod 0755 "$stage/apps/RTailscale" "$stage/apps/RTailscaleTray"
fi

ln -s ../../../../apps/RTailscale "$stage/data/deskbar/menu/Applications/R Tailscale"
cp "$here/packaging/tailscale.launch" "$stage/data/launch/tailscale"
# Starts the service right after installing; the launch job alone would only
# run it from the next boot on.
install -m 0755 "$here/packaging/post-install.sh" "$stage/boot/post-install/rtailscale.sh"
# Stops the service before the files go away, on removal and on an update
# (whose new post-install script then starts it again).
install -m 0755 "$here/packaging/pre-uninstall.sh" "$stage/boot/pre-uninstall/rtailscale.sh"
cp "$here/packaging/rtailscale-tray.launch" "$stage/data/user_launch/rtailscale-tray"
cp "$here"/README*.md "$here/LICENSE" "$stage/documentation/packages/$name/"
chmod 0644 "$stage/data/launch/tailscale" "$stage/data/user_launch/rtailscale-tray" \
	"$stage/documentation/packages/$name"/*

netdesc="tailscaled uses a TUN interface, so every application reaches the tailnet directly (IPv4) and MagicDNS names resolve system-wide; without the tunnel driver it falls back to userspace networking. A SOCKS5 proxy (127.0.0.1:1055) and an HTTP proxy (127.0.0.1:1056) are offered either way. It also includes the Tailscale SSH server, subnet routes, exit nodes and Taildrop"

cat > "$stage/.PackageInfo" <<INFO
name		$name
version		$VERSION-$REVISION
architecture	$arch
summary		"Tailscale for RenkuOS: the daemon, the CLI, the R Tailscale window and a Deskbar tray icon"
description	"An unofficial port of Tailscale $VERSION to RenkuOS/Haiku. $netdesc; the service is started at login, started again if it stops, and restarted when the network changes and the node does not follow; the tailscale command is the usual CLI; R Tailscale is a native window that shows the connection state and the devices in the tailnet, signs in and out, opens ssh to a device and sends files to it with Taildrop (also by dropping them on a device, or with RTailscale --send); files sent to this device go into ~/Downloads, with a notification; a Deskbar tray icon shows the state, this device's tailnet IP and name, and connects, disconnects, copies the IP and opens the admin console. Not affiliated with Tailscale Inc."
packager	"${PACKAGER:-RENKU <renku@localhost>}"
vendor		"$vendor"
copyrights {
	"2026 rainygirl"
	"Tailscale Inc & contributors"
}
licenses {
	"MIT"
	"BSD (3-clause)"
}
urls {
	"https://github.com/rainygirl/renkuos-rtailscale"
}
provides {
	$name = $VERSION
	cmd:tailscale = $VERSION
	cmd:tailscaled = $VERSION
	cmd:tailscaled_service = $VERSION
	cmd:taildrop_receive = $VERSION
	app:RTailscale = $VERSION
	app:RTailscaleTray = $VERSION
$extra_provides
}
requires {
	$requires
}
post-install-scripts {
	"boot/post-install/rtailscale.sh"
}
pre-uninstall-scripts {
	"boot/pre-uninstall/rtailscale.sh"
}
INFO

out=$here/dist/$name-$VERSION-$REVISION-$arch.hpkg
rm -f "$out"
if [ $native = 1 ]; then
	(cd "$stage" && package create -q "$out")
	package list "$out" | head -40
else
	remote=/tmp/rtailscale-hpkg.$$
	docker exec "$ARM64_CONTAINER" mkdir -p "$remote/root"
	COPYFILE_DISABLE=1 tar --no-xattrs --no-mac-metadata -cf - -C "$stage" . \
		| docker exec -i "$ARM64_CONTAINER" tar xf - --no-same-owner -C "$remote/root"
	# The Linux build of `package` reads file attributes from its build
	# tree's attribute emulation, <generated>/attributes/<inode>/, which
	# keeps the attributes of deleted files: a staged file that gets a reused
	# inode would carry another file's type, signature or icon into the
	# package (revision 9 had application/octet-stream on the
	# data/deskbar/menu/Applications folder). So the tool runs with a private
	# copy of its libraries whose emulation uses an empty directory of this
	# run: the package carries no file attributes (the programs' signatures,
	# names and icons are their resources), and the shared database is
	# neither read nor changed. The path in the library is replaced by one of
	# the same length.
	docker exec -i "$ARM64_CONTAINER" sh -s "$ARM64_GENERATED/objects/linux/lib" "$remote" <<'EOS'
set -e
mkdir -p "$2/lib" && cp "$1"/*.so "$2/lib/"
old=$(grep -ao '/[[:alnum:]/._-]*/attributes' "$2/lib/libroot_build.so" | head -1)
new="$2/a"; while [ ${#new} -lt ${#old} ]; do new="${new}a"; done
[ -n "$old" ] && [ ${#new} -eq ${#old} ] || { echo "cannot redirect $old" >&2; exit 1; }
OLD=$old NEW=$new perl -0777 -pi -e 's/\Q$ENV{OLD}\E\0/$ENV{NEW}\0/' "$2/lib/libroot_build.so"
grep -q "$new" "$2/lib/libroot_build.so" && mkdir "$new"
EOS
	# arm64 packages are zlib-compressed: the arm64 kernel once had trouble
	# with zstd heaps. The others keep the tool's default (zstd).
	compression=
	[ "$arch" = arm64 ] && compression="-z zlib"
	docker exec "$ARM64_CONTAINER" sh -c "
		set -e
		export LD_LIBRARY_PATH=$remote/lib
		P=$ARM64_GENERATED/objects/linux/arm64/release/tools/package/package
		cd '$remote/root' && \$P create -q $compression ../pkg.hpkg && \$P list ../pkg.hpkg | head -60
		if \$P list -a ../pkg.hpkg | grep -q '^ *<'; then
			echo 'the package has file attributes:' >&2
			\$P list -a ../pkg.hpkg | grep -B1 '^ *<' >&2; exit 1
		fi"
	docker cp "$ARM64_CONTAINER:$remote/pkg.hpkg" "$out"
	docker exec "$ARM64_CONTAINER" rm -rf "$remote"
fi
rm -rf "$stage"
echo "==> $out"
