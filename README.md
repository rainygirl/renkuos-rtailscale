<img src="icon.png" width="64" align="left" alt="">

# Tailscale for RenkuOS

English · [Italiano](README.it.md) · [日本語](README.ja.md) · [한국어](README.ko.md)

An unofficial port of Tailscale to RenkuOS (Haiku): the `tailscaled` daemon,
the `tailscale` CLI, and **R Tailscale**, a native window for them. Not
affiliated with Tailscale Inc.

![R Tailscale connected, on RenkuOS arm64](docs/rtailscale.png)

## Install with pkgman

| System | Commands |
| --- | --- |
| arm64 | `pkgman add-repo https://pkgman.rainygirl.com/arm64`<br>`pkgman install renkuos_rtailscale` |
| x86_64 | `pkgman add-repo https://pkgman.rainygirl.com/x86_64`<br>`pkgman install renkuos_rtailscale` |
| 32-bit x86 (x86_gcc2) | `pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2`<br>`pkgman install renkuos_rtailscale_x86` |

If `pkgman add-repo` fails with `Operation not supported`, that system's
network kit was built without TLS (RenkuOS arm64 images have it); use
`http://` instead of `https://` in the address.

The package installs `tailscale`, `tailscaled`, R Tailscale (in Deskbar ->
Applications), a Tailscale icon in the Deskbar tray, and a launch job that
starts the service at login. Installing also starts the service and puts the
icon into the tray right away, without a reboot; R Tailscale starts the
service as well if it finds it not running.

The service is kept running: if the daemon stops it is started again, with
growing waits while it keeps failing (one notification after five quick
failures in a row), and when the network changes - Wi-Fi back, a new
address - a node that does not follow by itself is restarted, which
reconnects it. A node you disconnected stays disconnected.

## Tray icon

The icon next to the clock is a dark tile of three-by-three dots with a badge
for the state: green connected, blue connecting, amber sign-in needed, red
with a bar the service is not running (the dots go dark). A disconnected
node is a gray tile without a badge. Its tooltip shows this device's tailnet
IP, its name and the tailnet. Click it for **Connect**/**Disconnect**,
**Sign in** (opens the sign-in page), **Copy IP**, **Open admin console**, and R
Tailscale. **Remove from Deskbar** takes it away for good; run
`RTailscaleTray` (in `/boot/system/apps`) to put it back.

On every architecture - arm64, x86_64 and, since revision 6 of its package,
32-bit x86 - the service uses a TUN interface: every program reaches
the tailnet directly, and MagicDNS names resolve system-wide, for which the
system's `resolv.conf` is replaced while the service runs. The tailnet is
reached over IPv4; IPv6 needs a Haiku network stack with a fix that is not
in released images yet. The service follows network changes (a cable or
Wi-Fi link going away and coming back) by itself; on 32-bit x86 its launcher
restarts the daemon after an address change instead. Details and the fallback
are in [docs/PORTING.md](docs/PORTING.md#using-it).

There too: the Tailscale SSH server (`tailscale up --ssh`), advertising
subnet routes and offering this machine as an exit node, and using another
device as an exit node (`tailscale set --exit-node=<name>`).

Or with one command, which picks the repository for the architecture by itself ([how it works](https://github.com/rainygirl/renkuos-rappmarket#install-with-one-command)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- renkuos_rtailscale
```

## Sign in

Open **R Tailscale** from Deskbar -> Applications and press **Sign in**. It
shows the sign-in link and opens it in the browser; the link can be opened on
any other device instead.

## Taildrop

Files can be sent to other devices in the tailnet, and received from them.

- **Send**: drop files from Tracker onto a device in R Tailscale's list, or
  select a device and press **Send file…**. Files dropped on R Tailscale's
  window or given to it on the command line wait until a device is chosen.
  From a Terminal: `RTailscale --send DEVICE FILE...` (the device by name,
  MagicDNS name or address), or Tailscale's own `tailscale file cp FILE
  DEVICE:`.
- **Receive**: files sent to this device land in `~/Downloads` and a
  notification says so; clicking it opens the file. Another folder can be
  named on the first line of `~/config/settings/tailscale/taildrop-folder`.

Taildrop needs the tailnet to allow it (it is on by default) and works
between devices of the same user.

## Install from a checkout

Without a package, from a checkout that has `dist/<arch>/` built:

```sh
./install.sh                 # into ~/config/non-packaged; --uninstall removes it
```

## Uninstall

```sh
pkgman uninstall renkuos_rtailscale
```

On 32-bit x86 the package to remove is `renkuos_rtailscale_x86`.

Removing or updating the package stops the running service first (an update
then starts the new one), so no old daemon is left running until the next
boot.

## 32-bit x86

The 32-bit package is `renkuos_rtailscale_x86`. Its daemon and CLI come from a
separate, much larger port with its own launcher (`tailscale-haiku`), build
instructions and notes: see [`i386/`](i386/). Since revision 6 it has what
the 64-bit packages have: the TUN interface, the Tailscale SSH server, subnet
routes and exit nodes. Since revision 7 it also connects to other devices
directly over UDP, as the 64-bit packages do, and uses DERP relays only
where a direct path cannot be found. Since revision 8 it has Taildrop too.

## AI disclosure

Parts of R Tailscale were developed with the assistance of AI coding tools
(Anthropic's Claude). All code has been reviewed and tested by the author.
