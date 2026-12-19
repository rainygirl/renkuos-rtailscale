# Tailscale for RenkuOS

[English](PORTING.md) | [한국어](PORTING.ko.md)

An unofficial port of Tailscale to RenkuOS (Haiku): the `tailscaled` daemon,
the `tailscale` CLI, and **R Tailscale**, a native window for them. Not
affiliated with Tailscale Inc.

Nothing here is a fork. It is patches you apply to an unmodified
`tailscale/tailscale` checkout, plus the build scripts, so you can see exactly
what was changed and why.

| architecture | what it is | state |
| --- | --- | --- |
| arm64 | `patches/` + `build.sh`, Go from [renkuos-golang](https://github.com/rainygirl/renkuos-golang) | built and run on RenkuOS arm64 (see [Verified](#verified)) |
| x86_64 | the same `patches/` + `build.sh`, Go from [korli/go](https://github.com/korli/go) | built with `build.sh x86_64` and run on Haiku x86_64, signed in to a tailnet (see [Verified](#verified)); not run on RenkuOS x86_64 |
| x86 (32-bit) | [`i386/`](../i386/), a separate and much larger port | packaged with R Tailscale as `renkuos_rtailscale_x86`; since revision 6 with the TUN interface, Tailscale SSH, subnet routes and exit nodes of the 64-bit port, since revision 7 with direct (UDP) connections and netcheck; run up to sign-in on RenkuOS x86_gcc2 under QEMU (see [Verified](#verified)) |

## Layout

```
build.sh                 build tailscale + tailscaled for arm64 or x86_64
install.sh               install dist/<arch>/ into ~/config/non-packaged
patches/                 the 64-bit change to the tailscale source
patches/haiku/           a Haiku network stack fix for IPv6 on TUN (not shipped)
deps/                    changes to three dependencies (wireguard-go, gvisor, pkg/sftp)
packaging/               tailscaled-service (how the daemon is run and kept running),
                         taildrop-receive (files sent to this device), launch jobs
tools/make-hpkg.sh       make the installable package, on RenkuOS or with Docker
gui/                     R Tailscale, the native window; gui/tray/ the Deskbar tray icon
tests/                   service-test.sh and taildrop-test.sh: tailscaled-service and
                         taildrop-receive against stand-ins, on any host
i386/                    the 32-bit x86 port, with its own README and scripts
```

## Why 32-bit is separate

The 32-bit port had to work around a Go runtime that could not be trusted:
no usable network poller, broken async preemption, a scheduler that hung at
startup. Its tailscale patch is about 2,700 lines, most of it avoiding those
faults, and its launcher restarts the daemon until a start succeeds.

The 64-bit Go ports do not have those faults, so none of that is carried
over. The 64-bit patch adds about 1,500 lines in 39 files and only does
what Haiku itself requires (the table below). Since revision 6 of
`renkuos_rtailscale_x86` the 32-bit patch carries all of it as well, on top
of its own changes; see [32-bit x86](#32-bit-x86).

| change | why |
| --- | --- |
| `wgengine/router/osrouter`: a router for Haiku | sets the tun interface's addresses (IPv4, and IPv6 where the stack allows it) and the tailnet routes with `ifconfig` and `route`; an exit node's default route goes in as eight routes from `1.0.0.0/8` to `128.0.0.0/1` |
| `net/dns`: write the system's `resolv.conf` | Haiku's resolver reads `/boot/system/settings/network/resolv.conf`, not `/etc/resolv.conf` |
| `cmd/tailscaled`: default to `userspace-networking` | the tunnel driver is not in every image; the service asks for `tun` first and falls back |
| `paths`: socket and state under `~/config/settings/tailscale` | Haiku has no `/var/run` or `/var/lib` convention |
| `paths`, `cmd/tailscale/cli`: stop calling `golang.org/x/sys/unix` | that module has no Haiku support |
| `ipn/ipnserver`: accept LocalAPI clients without peer credentials | Haiku does not expose them; the socket is mode 0600 in the owner's settings directory |
| `net/netmon`: read the interfaces and the default route with ioctls, and watch for changes | Go's `net.Interfaces()` returns nothing on Haiku, and with no interfaces netcheck skips every STUN probe, leaving the node relay-only. Changes come from the network stack's notifications (see [Network changes](#network-changes)) |
| `net/dns`: watch `resolv.conf` | net_server rewrites it on every DHCP lease; the daemon notices within two seconds and puts its resolver back |
| `ssh/tailssh`, `util/osuser`, `feature/ssh`: the Tailscale SSH server on Haiku | PTYs, terminal modes and window size through libroot's `ioctl`, users and shells from `/etc/passwd`, no `login` or `su` |
| `cmd/tailscaled`: subnets and exit node traffic in netstack | Haiku's IPv4 stack neither forwards packets nor translates addresses |
| `net/netns`, `wgengine/magicsock`: keep the daemon's own traffic out of the tunnel | needed while an exit node holds the default route; Haiku has no policy routing or socket marks |

`deps/` holds three more:

- **wireguard-go**: four build tags, so its stub implementations are used,
  and `tun/tun_haiku.go`, the TUN device. Haiku's tunnel driver has no clone
  device: configuring an interface named `tun/<n>` creates it and publishes
  `/dev/tun/<n>`, which carries bare IP packets, one per read or write.
- **gvisor**: 64 IP-identifier buckets instead of 2048. Each bucket is seeded
  from `crypto/rand`, and Haiku's `getentropy` can be very slow to produce
  8 KiB: on RenkuOS/arm64 this one initialization held startup for 36 to 45
  seconds. With the change the backend is ready in 2 seconds or less.
- **pkg/sftp**: two build tags, for the SFTP subsystem of Tailscale SSH.

Some of these need functions Go's `syscall` package for Haiku does not
offer (`ioctl`, ports, the generic syscall the network notifications use).
They are plain functions in `libroot.so`, which every Go binary on Haiku
links against, so they are called the way `golang.org/x/sys/unix` calls
libc on Solaris: a `//go:cgo_import_dynamic` declaration and
`syscall.sysvicall6`, without cgo. `net/netmon` and `ssh/tailssh` each
declare `__ioctl`; the linker merges the two into one import.

`patches/haiku/haiku-tun-ipv6.patch` is not part of the build: it is a
change to Haiku itself, see [IPv6](#ipv6).

### 32-bit x86

Up to revision 5 the 32-bit package ran the daemon in userspace-networking
mode only, without Tailscale SSH or routes. Two things stood in the way,
and both are fixed in revision 6:

- **Every signal crashed a 32-bit Go program.** The runtime imported
  `sigaction` unversioned, and libroot binds an unversioned reference to
  its `LIBROOT_BASE` version, the BeOS-compatible one: it read Go's struct
  sigaction with a BeOS layout and called the handler BeOS-style, with the
  registers copied onto the stack and no siginfo. Go's handler then read a
  null siginfo. So SIGTERM, SIGWINCH and SIGCHLD all ended the process with
  a segmentation fault, and SIGCHLD made `os/exec` unusable: the first child
  process (`ifconfig`, `route`, a shell) killed the daemon. The TUN
  interface is set up with `ifconfig`, and Tailscale SSH starts shells.
  `i386/go-runtime/go-haiku386-signals.patch` imports `__sigaction` and
  `__sigprocmask` and takes the standard SA_SIGINFO frame. With it a
  SIGTERM shuts the daemon down cleanly, as on 64-bit.
- **The Haiku files of the 64-bit patch assumed 64-bit structures.**
  `struct ifreq` is 84 bytes on 32-bit x86, not 88; `struct route_entry`
  holds 4-byte pointers; `struct ifconf` and `struct ifaliasreq` have
  different offsets; and `read_port_etc`'s 64-bit timeout takes two argument
  words. The 32-bit patch has those files with sizes and offsets that follow
  the pointer size, and reads the notification port with `read_port`.

Up to revision 6 the 32-bit daemon also reached its peers through DERP
relays only. The port had been written when its Go runtime had no working
network poller and every socket blocked an OS thread, so its tailscale
patch turned all UDP off in `wgengine/magicsock`: the connection was
always in "TCP 443 only" mode, the WireGuard bind opened no UDP receive
loops, and the daemon's netcheck was replaced by a fixed report that named
one DERP region without probing. Sockets have been on a working poller
since (`go-haiku386-netpoll.patch`, `go-haiku386-sockets.patch`), so
revision 7 drops those three changes and `magicsock` is upstream's again,
as on 64-bit: UDP sockets for IPv4 and IPv6, STUN and netcheck, and direct
connections, with DERP as the fallback. The `tailscale netcheck` command
was never changed and works too. Port mapping (NAT-PMP, PCP, UPnP) is not
built in on any architecture.

What stays different on 32-bit x86:

- The launcher, `tailscale-haiku`, still runs the daemon with `GOMAXPROCS=1`
  and restarts a start that wedges. It no longer runs `tailscale up` (which
  overwrote preferences such as `--ssh`, an exit node or `--accept-dns`):
  the backend starts with the saved preferences by itself, as on 64-bit.
  Nodes signed in through an older launcher, which forced
  `--accept-dns=false`, get MagicDNS back once.
- It follows a change of address by restarting the daemon, not by itself.

## Install

Without a package, from a checkout that has `dist/<arch>/` built:

```sh
./install.sh                 # into ~/config/non-packaged; --uninstall removes it
```

Or with a package built by `tools/make-hpkg.sh`:

```sh
pkgman install ./renkuos_rtailscale-1.102.0-6-arm64.hpkg
```

The package installs `tailscale`, `tailscaled`, `tailscaled-service`,
R Tailscale (in the Applications menu), and a launch job that starts the
service at login. `install.sh` installs the same files without the launch
job.

Then open **R Tailscale** and press **Sign in**. It shows the sign-in link
and opens it in the browser; the link can be opened on any other device
instead.

## Using it

On every architecture `tailscaled` opens a TUN interface (`tun/0`, or the
first one that is free). The system then has a route to every device of the
tailnet and resolves MagicDNS names, so any program reaches the tailnet
directly, and other devices reach this machine's own services, sshd
included:

```sh
ping my-laptop
ssh user@my-laptop
```

Three things to know about this mode:

- **IPv4, and IPv6 only with a fixed network stack.** See [IPv6](#ipv6).
- **`resolv.conf` is replaced** while the service runs, with the original
  kept beside it as `resolv.pre-tailscale-backup.conf`; `tailscale set
  --accept-dns=false` leaves it alone. The daemon puts the file back when it
  stops on SIGTERM or SIGINT, and `tailscaled-service` runs `tailscaled
  --cleanup` after the daemon ends and before the next start, which covers
  a daemon killed with `kill -9`.
  net_server rewrites the file when it reconfigures an interface (a DHCP
  renewal, for one); the daemon watches the file and writes its own
  version back within about two seconds.
- **The interface is taken down, not removed,** when the service stops, and
  reused by the next start. Removing it right after closing the device can
  leave the name unusable for a while.

Where the image has no tunnel driver (and on 32-bit x86 before revision 6
of its package), the daemon runs in userspace-networking mode instead: it does **not** route the operating
system's traffic, and names do not resolve through MagicDNS. `TS_TUN=
userspace-networking` in the environment of `tailscaled-service` forces
that mode. R Tailscale's bottom line says which mode is in effect.

In both modes the service opens two proxies, which in userspace mode are the
way applications reach the tailnet:

| | address |
| --- | --- |
| SOCKS5 | `127.0.0.1:1055` |
| HTTP proxy | `127.0.0.1:1056` |

In userspace mode ssh goes through the CLI:

```sh
ssh -o ProxyCommand='tailscale nc %h %p' user@100.x.y.z
```

R Tailscale's **SSH** button runs exactly that in a Terminal window for the
selected device.

### Network changes

The daemon reads the interfaces, their addresses and flags, and the default
route from the kernel with the ioctls Haiku's own `ifconfig` and `route`
use. It subscribes to the network stack's notifications (the port
interface that `start_watching_network()` wraps) for interfaces that come,
go or change and for links that go up or down, and checks the routing table
every five seconds as well, because route changes have no notification. An
interface whose device has lost its link counts as down. So pulling a cable
or losing Wi-Fi pauses the node ("all links down"), and when the link is
back it rebinds its sockets, finds its public address again and
reconnects, without a restart.

### IPv6

The router gives the tun interface the node's IPv6 address (`fd7a:...`)
and the IPv6 routes of the tailnet next to the IPv4 ones. The Haiku network
stack of released images refuses that address on a tunnel interface
(`ifconfig: Setting address failed: Invalid Argument`): it registers no IPv6
datalink protocol for tunnel devices. The daemon then logs that once and
goes on with IPv4 only, which works as before.

`patches/haiku/haiku-tun-ipv6.patch` is the fix, to Haiku's network stack
(`stack` and the `loopback_frame` datalink protocol), not to tailscale; with
it the interface takes the IPv6 address and the tailnet is reachable over
IPv6 too. It is not part of this package, since it means replacing kernel
add-ons; see the patch's description. An IPv6 default route (an exit node's
`::/0`) is never installed, so with an exit node IPv6 traffic to the
internet does not go through it.

### Tailscale SSH

The daemon can serve SSH to the tailnet itself, with the tailnet's identity
and access rules instead of keys and passwords:

```sh
tailscale up --ssh            # or: tailscale set --ssh
ssh user@this-machine         # from another device in the tailnet
```

The tailnet policy's `ssh` rules decide who may log in as which user, and
`check` rules ask for a fresh sign-in in the browser first, as everywhere.
The user names are this machine's: Haiku has one account (`user` on Haiku,
`baron` on RenkuOS), found in `/etc/passwd` with its home and shell. Allow
that name in the policy's `ssh` rule (`"users": ["baron"]`).

What differs from Linux:

- No `login`, `su` or PAM: the shell from `/etc/passwd` is started directly
  in the user's home, with `PATH` set the way Haiku's Terminal sets it.
- Every Haiku user has UID 0, so a session has full rights over the
  machine, as a local Terminal does.
- Interactive sessions get a pseudo-terminal with the client's terminal
  modes and window size. The SFTP subsystem is built in.

### Subnet router and exit node

The machine can offer routes to its LAN, or all of the internet, to the
tailnet, and can send its own internet traffic through another device:

```sh
tailscale set --advertise-routes=192.0.2.0/24   # then approve in the admin console
tailscale set --advertise-exit-node               # likewise
tailscale set --exit-node=<device>                # use another device; no approval needed
tailscale set --exit-node=                        # stop using it
```

**Offering routes or an exit node** works through netstack, as on FreeBSD
and Windows: packets from the tailnet to the advertised networks end in the
daemon's own TCP/IP stack, which opens ordinary sockets to the real
destination. Haiku's IPv4 stack neither forwards packets nor translates
addresses, so the kernel's route table is not used for this. TCP and UDP
are carried; ping is answered by running Haiku's `ping`.

**Using an exit node** changes the system's routes. The default route is
not replaced: eight routes from `1.0.0.0/8` to `128.0.0.0/1` through
`tun/0` cover the internet and win over it, and the physical default route
stays (`0.0.0.0/8` is left out, as `route` takes any route to `0.0.0.0` for
the default route). The LAN stays reachable, its on-link route being more
specific. So that the daemon's own traffic (control server, DERP, STUN, and
WireGuard to the exit node and the other peers) does not loop into the
tunnel, each remote address it talks to gets a host route through the
physical gateway before its first packet. Turning the exit node off, or
stopping the daemon with SIGTERM, removes all of these routes again.
While they exist they are also listed in `bypass-routes` in the state
directory, so that those of a daemon killed with `kill -9` are removed by
`tailscaled --cleanup` (which `tailscaled-service` runs after the daemon
ends) or by the next start.

Limits:

- IPv4 only: no IPv6 default route (see above).
- The host routes go through the gateway that was the default when the
  exit node was turned on. If the network's gateway changes while the exit
  node is in use, restart the service.

The CLI needs no `--socket` option; the port's default path is the one the
service uses:

```sh
tailscale status
tailscale netcheck
```

### Taildrop

Since revisions 11 (arm64), 10 (x86_64) and 8 (32-bit) the daemon and the
CLI are built with Taildrop, and with the PeerAPI it runs over.

Receiving: the package's second launch job runs `taildrop-receive`, which
keeps `tailscale file get --loop --conflict=rename` going. Files sent to
this device wait in the daemon's inbox (under the state directory) until
it moves them to `~/Downloads`, or to the folder named on the first line of
`~/config/settings/tailscale/taildrop-folder` (a leading `~` is the home
folder); a file whose name is taken gets a numbered name. Each file gets
its MIME type (`mimeset`) and a notification, in English or Korean by the
system's language, that opens the file when clicked. The script logs to
`taildrop.log` beside the daemon's log and restarts the CLI if it ends.

Sending, from R Tailscale:

- drop files from Tracker onto a device in the list (the row under the
  pointer is selected while dragging), or
- select a device and press **Send file…**, which opens a file panel, or
- drop files on R Tailscale's window, or open it with files
  (`RTailscale FILE...`): they wait, and the button says **Send N file(s)**
  until a device is chosen.

A line under the buttons shows the progress; failures are shown with the
daemon's reason. When the window is not active a notification reports the
result. The button is disabled, with the reason in its tooltip, for a
device that cannot receive (offline, another user's, Taildrop not allowed
in the tailnet).

From a Terminal:

```sh
RTailscale --send my-laptop report.pdf photo.jpg   # name, MagicDNS name or address
tailscale file cp report.pdf my-laptop:
```

`RTailscale --send` uses the running R Tailscale if there is one, prints
the result, and exits with 0 when every file was sent, 1 when one was not,
2 for a usage error. Taildrop works between devices of the same user, and
the tailnet's policy must allow it (it does by default).

On Haiku the PeerAPI client keeps no idle connections. On x86_64 the
daemon's sockets were seen blocking in the kernel; closing an idle PeerAPI
connection then waited for a read that never returned, while holding the
HTTP transport's lock, so every later send hung until the daemon was
restarted. The change is in `net/tsdial` in both patches.

### R Tailscale

![R Tailscale connected, on RenkuOS arm64](rtailscale.png)

- connection state, this device's name and address, the tailnet's name
- sign in, sign out, connect, disconnect
- the devices in the tailnet: online or not, address, operating system, and
  whether the path to it is direct or through a relay
- copy a device's address (double-click the row), or open ssh to it
- send files to a device with Taildrop (see [Taildrop](#taildrop))
- starts the service if it is not running

It speaks to the daemon's LocalAPI over its Unix socket directly, so it shows
what `tailscale status` shows without running the CLI. English and Korean.

## Build

The Go binaries, on any machine with a Haiku-capable Go for the target (see
the header of `build.sh` for where to get one):

```sh
GO=/path/to/go ./build.sh arm64      # -> dist/arm64/
```

On RenkuOS arm64 itself, `pkgman install golang_bin` provides that Go and
`./build.sh arm64` builds natively.

R Tailscale:

```sh
cd gui && make                        # on RenkuOS
gui/tools/cross-build.sh arm64        # or cross-compile with Docker
cp gui/dist/arm64/RTailscale dist/arm64/
```

The tray icon (Docker; on 32-bit x86 it is built with gcc2, as Deskbar there
loads only gcc2 add-ons):

```sh
gui/tray/cross-build.sh arm64         # arm64 | x86_64 | x86_gcc2
```

The 32-bit `tailscale` and `tailscaled` are built by `i386/install.sh`,
which builds a patched Go toolchain on the way (`make-hpkg.sh` takes the
launcher from `i386/scripts/run-native.sh`, not from there):

```sh
i386/install.sh --prefix "$PWD/dist/x86_gcc2"
gui/tools/cross-build.sh x86 && cp gui/dist/x86/RTailscale dist/x86_gcc2/
gui/tray/cross-build.sh x86_gcc2
```

The package, on RenkuOS, or elsewhere with the same Docker build trees:

```sh
tools/make-hpkg.sh                    # on RenkuOS: this machine's architecture
REVISION=7 tools/make-hpkg.sh arm64
```

`sh tests/service-test.sh` checks, on any host, how `tailscaled-service`
keeps the daemon going: restarts with growing waits, network changes, a
disconnected node left alone, a daemon that stops answering.
`sh tests/taildrop-test.sh` checks `taildrop-receive` the same way: the
folder, notifications, numbered names, one copy at a time, the CLI started
again, the folder setting and the Korean text.

The x86_64 binaries of revision 10 were built with the head of korli/go's
golang-1.27-haiku branch, which by then reported Go 1.27.5.

## Verified

On RenkuOS arm64 (QEMU, hrev60072), with Go 1.27.4 and tailscale v1.102.0:

- `tailscaled` starts and the backend is ready in 2 s or less
- `tailscale netcheck`: UDP works, the public IPv4 address is found, DERP
  latencies are measured
- the control plane is reached and returns a sign-in link
- R Tailscale shows the service-stopped and sign-in states and the link,
  and its button starts the service
- `build.sh arm64` from a clean checkout; R Tailscale cross-compiled for
  arm64 and x86_64
- `install.sh`, and `tools/make-hpkg.sh` producing a package with the
  expected contents
- signed in to a real tailnet: `tailscale status` lists the peers,
  `tailscale ping` reaches one peer directly (13 ms on the LAN) and another
  first over DERP and then directly
- `tailscale nc`, the SOCKS5 proxy and the HTTP proxy (CONNECT) each reach a
  peer's sshd by its MagicDNS name and read its banner; the SOCKS5 proxy
  also reaches the internet
- `ssh` with `tailscale nc` as its ProxyCommand, the command the SSH button
  runs, gets as far as the peer's authentication
- R Tailscale shows the connected state, this device's name and address,
  and the peer list with direct/relay/offline
- R Tailscale's buttons, clicked: **Copy IP** puts the selected device's
  address on the clipboard, **SSH** opens a Terminal that reaches the peer's
  host key prompt
- inbound: another device in the tailnet opens an ssh session to this
  machine's sshd through its tailnet address
- the package: copied into `~/config/packages` it is activated at once, the
  binaries appear in `~/config/bin` and R Tailscale in the Applications
  menu
- the launch job: after a restart the service is running as the job
  (`launch_roster info` shows it) and the node is back in the tailnet with
  no one starting it. The job is in `data/launch`; `data/user_launch` is
  only read from `/system`, so a package in `~/config/packages` shipping
  it there is ignored

On Haiku x86_64 (nightly hrev60450 under QEMU, not RenkuOS), with binaries
from `build.sh x86_64` and korli/go (golang-1.27-haiku, Go 1.27.4):

- `install.sh`; `tailscaled` starts, the backend is ready in under 1 s
- `tailscale netcheck`: UDP works, public IPv4 found, DERP latencies
- the control plane returns a sign-in link, and R Tailscale shows it
- signed in to a real tailnet: `tailscale status` lists the peers,
  `tailscale ping` reaches one peer directly (10 ms) and another over DERP
- `tailscale nc`, the SOCKS5 proxy and the HTTP proxy (CONNECT) each reach a
  peer's sshd by its MagicDNS name and read its banner; the SOCKS5 proxy
  also reaches the internet
- `ssh` with `tailscale nc` as its ProxyCommand gets as far as the peer's
  authentication
- R Tailscale shows the connected state and the peer list with
  direct/relay/offline

The packages, as published on pkgman.rainygirl.com:

- arm64 (RenkuOS) and x86_64 (Haiku nightly): `pkgman install
  renkuos_rtailscale` from the repository installs into `/system`, the
  service started from there rejoins the tailnet, and R Tailscale shows the
  connected state with its icon in the Deskbar
- 32-bit (Haiku x86_gcc2 nightly hrev60450 under QEMU): `pkgman install
  renkuos_rtailscale_x86`, then `tailscaled-service` runs the i386 launcher,
  the daemon becomes ready, and R Tailscale shows the sign-in link

TUN mode, signed in, with the `1.102.0-2` packages (installed from the file
first, then again with `pkgman install` from pkgman.rainygirl.com):

- arm64 (RenkuOS, hrev60072) and x86_64 (Haiku nightly hrev60450): the
  service opens `tun/0`; `ping` and `curl` reach a peer by its MagicDNS name
  with no proxy; another device pings the machine and reads the banner of
  its sshd; the internet is still reached
- arm64: five rounds of starting the service and killing the daemon with
  `kill -9`; each time `resolv.conf` and the routing table were back as
  before and the next start reused `tun/0`. With an unusable tun name the
  daemon fell back to userspace networking and the SOCKS5 proxy worked.
  R Tailscale shows the TUN line.
- x86_64: the daemon stops on SIGTERM and takes the interface down

Revision 3 is arm64 only: the same source built with a Go toolchain that no
longer prints `234567` at startup. On RenkuOS arm64 it was installed from the
file over revision 2 and then from pkgman.rainygirl.com; `tailscale version`
prints only the version, the service opens `tun/0`, a peer answers `ping` and
its sshd banner by MagicDNS name, and the Mac mini pings back.

Revision 5 on arm64 (RenkuOS live image, hrev60072, Go toolchain with the
signal fix) and revision 4 on x86_64 (Haiku nightly hrev60450), both under
QEMU, installed from the file with `pkgman install`, service started with
`tailscaled-service`, signed in, TUN mode:

- both: `tun/0` up with the node's IPv4 address; `ping my-laptop` and `curl`
  to an HTTP server on that peer by MagicDNS name; `kill -TERM` of
  `tailscaled` stops it, the service script ends, `tun/0` is down, the
  tailnet routes are gone and `resolv.conf` is the DHCP one again;
  started again, the node is back and the peer answers
- both: the IPv6 address is refused by the stock stack, logged once, and
  IPv4 works as before
- arm64: the virtual NIC's link switched off and on with QEMU's `set_link`:
  the daemon logs "all links down; pausing", and 20 s after the link is back
  "LinkChange: major, rebinding"; the peer is reached again directly
- arm64: `tailscale up --ssh` is accepted and the host keys are published.
  From a Mac in the tailnet (OpenSSH), after the policy's check was
  approved in the browser: a command runs as `baron` (UID 0, shell
  `/bin/bash`) and its exit status comes back; stdin piped into a remote
  command arrives; an interactive session gets `/dev/tt/p0` with the
  client's window size, follows a resize (SIGWINCH), Ctrl-C interrupts
  `cat`, and `exit 4` comes back as 4; `scp` (SFTP and the legacy `-O`
  protocol) and `sftp` copy a 300 KB file both ways with matching checksums
- arm64: `tailscale set --exit-node=tokyo`: the eight routes through
  `tun/0` and host routes for the daemon's peers, DERP and control servers
  through the physical gateway appear, the public address seen from the
  internet becomes the exit node's, the tailnet peer is still reached;
  `--exit-node=` removes the routes, and the routing table and
  `resolv.conf` are byte-for-byte as before. With the exit node on, a
  `kill -9` of the daemon: the service's cleanup takes `tun/0` and its
  routes away and restores `resolv.conf`; four host routes through the
  gateway stayed, as described under the limits. Started again, the exit
  node was in use again (the preference is kept)
- x86_64: after a restart of the machine with the package in `/system`,
  the launch job started the service (`launch_roster info` shows it
  running) and the node was back in the tailnet; it stayed up and reached
  the peer for the six minutes it was watched
- x86_64: once, about ten minutes after the package was reinstalled and
  the service started by hand from an ssh session, the daemon was found
  gone; its log was lost (the machine was powered off). Not reproduced
  since, see below

Revision 6 on arm64 and revision 5 on x86_64 (the same machines as above,
QEMU, installed from the file, signed in, TUN mode): the host routes of an
exit node are recorded and removed after `kill -9`.

- arm64: with `--exit-node=tokyo` (the public address is the exit node's,
  `bypass-routes` lists the pinned host routes): `kill -9` of the daemon,
  and the service's `--cleanup` removed all 13 host routes; the routing
  table (`route list inet`, sorted, md5) was identical to the one before
  the service first started. Started again, the exit node was in use again;
  then `kill -9` of both the service script and the daemon left 53 routes
  through the gateway, and `tailscaled --cleanup` alone removed the 52
  recorded ones, giving the same table. A third time, the daemon was started
  by hand after such a `kill -9`: its own start removed the 56 recorded
  routes, and with `--exit-node=` the table was identical to the one with
  the daemon running without an exit node
- both: the service started, `ping my-laptop` by MagicDNS name answered;
  `kill -TERM` of the daemon ended the service script, took `tun/0` down
  and left the routing table and `resolv.conf` as before the start
- x86_64: with `--exit-node=tokyo`, `kill -9` of the daemon: the service's
  `--cleanup` removed the 6 recorded host routes and the routing table was
  identical to the one before the service started; started again with the
  exit node, `--exit-node=` gave the table of the daemon without one

The x86_64 daemon that vanished was looked for again on Haiku nightly
hrev60450 with revision 5, signed in as a TUN node, with the daemon's log
followed over ssh into a file outside the VM, the syslog followed the same
way, and every minute the team list, free memory, `tailscale status` and a
`ping` of a peer by MagicDNS name:

- started by `tailscaled-service` with `nohup` from ssh: 61 minutes
- `tailscaled-service &` typed into an interactive ssh session (a pty,
  no `nohup`), whose connection was then cut by killing the ssh client: 61
  minutes; the session's shell went away, the daemon stayed
- `tailscaled` itself with `nohup`, output into its log, from an ssh
  command that then ended: 60 minutes
- then, with that daemon running, another revision of the package
  installed with `pkgman install`: the daemon kept running from the
  deactivated package and was watched for 12 more minutes

In each run the daemon stayed the same team, every ping was answered, the
system's used memory stayed between 340 and 356 MB (425 MB for a moment
while pkgman ran), and neither the daemon's log nor the syslog shows a
panic, a fatal error, a signal or the debug_server. tailscaled handles only
SIGINT and SIGTERM, so a SIGHUP would end it unless it was started with
`nohup`; but on this Haiku neither a background job nor a foreground Go
program of an ssh session (`tailscale debug watch-ipn`) got one when the
session's connection was cut, while `kill -HUP` does end such a program.
So the disappearance was not reproduced, and its cause is unknown. Starting
the service with `nohup`, or through the launch job, rules the SIGHUP out.

Revision 6 of the 32-bit package, on the RenkuOS x86_gcc2 image (hrev60072,
the VAIO P build) under QEMU (`-cpu n270 -smp 1`), not signed in:

- a Go program built with the patched toolchain survives SIGCHLD, SIGWINCH,
  SIGURG and SIGUSR1 (each one killed it before), and `os/exec` runs a child
  and collects its status
- the package installed from the file over revision 5 (whose service was
  running): the old launcher and daemon were stopped by revision 5's
  pre-uninstall script, the new service started at once with `tun/0` up
  (MTU 1280), `tailscale version` prints `1.102.0`, `tailscale status`
  says `Logged out.`; `resolv.conf` was as before
- after a restart of the machine the launch job started the service
  (`launch_roster info` shows it running) and `tun/0` was up again
- `tailscale set --ssh --advertise-exit-node --advertise-routes=...` is
  accepted and shows in `tailscale debug prefs`, and so is undoing it
- SIGTERM to the launcher: the daemon logs the signal, shuts down within
  4 s, `tun/0` is down; `pkgman uninstall` stops both the same way within
  6 s, and leaves `resolv.conf` and the routing table as they were

Revision 7 of the 32-bit package, the same image and QEMU machine (QEMU's
user-mode NAT), not signed in, the service at `GOMAXPROCS=1` as before:

- the daemon opens its UDP sockets (IPv4 and IPv6, seen in `netstat`), and
  frames sent to them arrive (logged with `TS_DEBUG_DISCO=1`)
- `tailscale netcheck`: `UDP: true`, the public IPv4 address and port,
  `IPv6: no, but OS has support`, nearest DERP Tokyo, latencies for 15
  regions (the farthest ones gave none within netcheck's time limit)
- 20 netchecks in a row against the running service, while 80,000 junk and
  disco-looking UDP datagrams were sent to its two sockets: 20 of 20 said
  `UDP: true`; the daemon was the same team with the same thread count for
  the next 5 minutes, and neither its log nor the system shows a panic, a
  fatal error or a debug_server report
- `pkgman uninstall` stopped the service in 8 s, both UDP receive loops
  ended, `tun/0` was down and `resolv.conf` unchanged

Taildrop, with revision 11 on arm64 (RenkuOS live image), 10 on x86_64
and 8 on 32-bit x86 (RenkuOS images), each under QEMU, installed from the
file. The tailnet was a local headscale control server in a container on
the host, never a real tailnet. Each VM ran two nodes: the package's
service in TUN mode, and a second `tailscaled` in userspace mode with its
own socket and state, signed in as another node of the same user; they
reached each other directly.

- received, all three: files sent with `tailscale file cp` from the other
  node landed in `~/Downloads` with matching MD5s (up to 20 MB on arm64,
  12 MB on x86_64, 1 MB on 32-bit), with Korean names and names with
  spaces and parentheses, a MIME type set, and a notification with the
  icon and the size; clicking it opened the file (arm64)
- sent, all three: `RTailscale --send` with one and two files (up to 40 MB
  on arm64, 25 MB on x86_64, 3 MB on 32-bit): the other node's `tailscale
  file get` got them with matching MD5s, the command printed the result and
  exited 0, a notification reported it
- arm64: files dragged from a Tracker window onto the device's row, with
  the progress line and the result; **Send file…** and its file panel;
  files given on the command line waiting for **Send N file(s)**; x86_64
  and 32-bit: the last of these, by clicking in the window
- arm64: a send to a node whose daemon was killed during the transfer
  ended with an error and exit status 1
- x86_64: a send after the PeerAPI connection had been idle for two
  minutes (this is what hung before keep-alives were turned off), and a
  send into a full disk, reported with the daemon's error
- `taildrop-receive`: one copy at a time, the CLI started again after it
  ended, the log; the 32-bit CLI's connection lines (by the host test)

On 32-bit a 6 MB file from the second node stopped after 336 KB while both
daemons ran at `GOMAXPROCS=1` on QEMU's single emulated Atom core, which
was then too busy to answer ssh for minutes; smaller files went through
in both directions.

Not verified:

- **in TUN mode**: a DHCP renewal while connected, a machine that sleeps
  and wakes, accepting subnet routes; network changes on x86_64, and
  there an exit node beyond the test above
- **IPv6** over the tailnet: needs the Haiku stack fix, which is not part of
  these tests
- **advertising** subnet routes or an exit node with these packages (it
  needs admin approval)

- **on x86_64**: R Tailscale's SSH and Copy IP buttons, and inbound
  connections
- **on 32-bit**: anything past the sign-in link: signed in, TUN traffic,
  direct connections to peers (and the daemon's own netcheck and STUN,
  which run only with a DERP map from the control server), MagicDNS, Tailscale SSH sessions, subnet routes, an exit node, a network
  change. The i386 port itself was developed on a signed-in machine, in
  userspace mode (see `i386/`); revisions 6 and 7 were run under QEMU
  only, not on real hardware
- **the launch job of a package in `/system` on arm64**: seen working on
  x86_64 and for a package in `~/config/packages`
- **Taildrop** with a real Tailscale control server, with peers on other
  systems (all tests above ran between two Haiku nodes), through a DERP
  relay, and on real hardware
- serve/funnel and the other features the minimal build omits

## Known limits

- A `tailscale` command whose output is piped into a program that exits
  early (`tailscale netcheck | head`) has been seen to hang instead of
  dying from SIGPIPE. Redirect to a file, or let it finish.
- A daemon killed with `kill -9` cannot clean up itself; the
  `tailscaled --cleanup` that `tailscaled-service` runs afterwards restores
  `resolv.conf`, takes the interface down and removes an exit node's host
  routes. A daemon killed that way and started by hand, without the
  service, does the same when it next starts. `kill <team>` (SIGTERM)
  remains the clean way to stop it. On RenkuOS/Haiku a shutdown begun by
  SIGTERM or SIGINT that has not finished after 5 s, or a second signal,
  ends the daemon at once; the goroutines are written to its log first,
  and the service script's `--cleanup` restores the system as after
  `kill -9`.
- The package's pre-uninstall script stops the service (the launch job,
  `tailscaled-service` or the 32-bit launcher, then any daemon from the
  package's files: SIGTERM, SIGKILL after about 13 s) before its files go
  away, on removal and on an update; the post-install script does the same
  for a service left running by a revision that had no such script, then
  starts the new one.
- R Tailscale opens the sign-in link in the default browser. On the arm64
  test image WebPositive crashed while starting (inside WebKit's time zone
  setup, before loading anything). The link stays in the window with a
  **Copy link** button, and works from any other device.
- No Deskbar tray item yet; R Tailscale is a window.
- R Tailscale lists itself in its resources as taking any file, but the
  packaged program carries no attributes and the registrar enters an
  application into the MIME database only by its `BEOS:APP_SIG`
  attribute, so Tracker does not offer it in "Open with" yet, nor take
  files dropped on its icon. Drop files on its window instead.
- The x86_64 daemon's sockets block in the kernel (its goroutines wait in
  `read`, `accept4` and `connect` rather than in the network poller). A
  connection the other side neither answers nor closes holds a thread
  until the kernel gives up on it.

## Licensing

The port's own material here - scripts, R Tailscale, docs, and the patch
files as authored works - is MIT; see `LICENSE`.

Patched code keeps its upstream license. Tailscale's source, including files
added by the patches, remains BSD-3-Clause, Copyright (c) Tailscale Inc &
contributors. gvisor and wireguard-go keep their own licenses. Tailscale is
a trademark of Tailscale Inc.

## AI disclosure

Parts of R Tailscale were developed with the assistance of AI coding tools
(Anthropic's Claude). All code has been reviewed and tested by the author.
