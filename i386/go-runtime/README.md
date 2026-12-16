# Go runtime patches for haiku/386

These patch the Go toolchain, not Tailscale. `../build.sh` (installed as
`haiku32/build.sh`) applies them in the order below to a checkout of
korli's Haiku Go tree; you only need to apply them by hand if you are working on
the runtime itself.

Apply order matters - later patches depend on earlier ones:

1. `go-haiku386.patch` - the base `haiku/386` port
2. `go-haiku386-netpoll.patch` - working netpoller
3. `go-haiku386-preempt.patch` - async preemption
4. `go-haiku386-sockets.patch` - sockets registered with the netpoller
5. `go-haiku386-semacreate.patch` - semaphore creation out of `lock2`
6. `go-haiku386-osyield.patch` - the startup hang
7. `go-haiku386-mmap.patch` - `mmap`'s 64-bit `off_t`
8. `go-haiku386-signals.patch` - signals: `__sigaction`, the SA_SIGINFO frame

`go-haiku386-diag.patch.txt` is deliberately not applied. It is the
investigation harness: it makes `sysmon` print the scheduler's own view and
throw when no P has scheduled anything for `GOHAIKUSTALLPANIC` seconds. Apply it
by hand when chasing a hang, because on Haiku `strace` will not attach to a
running team, `SIGQUIT` to a wedged process prints nothing, and a watchdog
goroutine cannot run when nothing can be scheduled - `sysmon` can, because it
runs without a P.

`gvisor-haiku386.patch`, `wireguard-go-haiku.patch` (build tags and the TUN
device; the same file as `../../deps/wireguard-go-haiku.patch`) and
`sftp-haiku.patch` (build tags, for Tailscale SSH's SFTP) patch those
dependencies and are applied to the module cache by the build script.

## Signals

`go-haiku386-signals.patch` fixes what made every signal fatal. The runtime
imported `sigaction` and `sigprocmask` without a symbol version, and
libroot binds an unversioned reference to `LIBROOT_BASE`, the BeOS
compatibility version. That `sigaction` read Go's struct with the BeOS
layout (a 32-bit mask: the high half of Go's 64-bit mask landed in
`sa_flags`) and installed the handler as a BeOS one, called with the
registers copied onto the stack and no siginfo. `go-haiku386-preempt.patch`
adapted `sigtramp` to that stack layout, but Go's handler still read the
siginfo through a null pointer, so SIGCHLD, SIGTERM, SIGWINCH and the rest
all ended in a segmentation fault - and with SIGCHLD, every `os/exec`.
The patch imports `__sigaction` and `__sigprocmask` (the implementations
behind the current versions), and `sigtramp` takes the standard frame,
`handler(sig, siginfo, ucontext, userdata)`, saving BX, SI, DI and BP for
the C wrapper that calls it. `readelf --dyn-syms` on libroot shows the
versions: `sigaction@LIBROOT_BASE` and `sigaction@@LIBROOT_1_ALPHA4`.

## The one worth reading

`go-haiku386-osyield.patch` is a one-line fix with a long tail:

```go
sysvicall1(&libc_snooze, 0)      // wrong: pushes one 32-bit word
sysvicall2(&libc_snooze, 0, 0)   // right: bigtime_t is two words
```

`snooze()` takes a 64-bit `bigtime_t` of microseconds. Passing one word left the
high half as whatever the stack held, so when it was non-zero this "yield" slept
for `(garbage << 32)` microseconds. `lock2` calls `osyield()` in its spin phase
while holding `m.locks` and a P, so the thread froze inside libc still holding
the P and the whole scheduler stopped, CPU idle.

General lesson for this port: **any libc function taking a 64-bit value needs
two argument words on 386.** `mmap`'s `off_t` had the same bug (patch 7). Audit
new `sysvicall` calls for it.

## Licensing

These patch files are MIT as authored works (see `../LICENSE`). The code they
modify is the Go standard library and runtime, BSD-3-Clause, Copyright (c) The
Go Authors; patched files remain under that license. gvisor is Apache-2.0,
wireguard-go is MIT and pkg/sftp is BSD-2-Clause.
