#!/bin/sh
# Runs packaging/taildrop-receive on any POSIX host against stand-ins for
# tailscale ("file get --loop --verbose" as the real CLI prints it), notify,
# mimeset, locale and finddir, and checks what a user would see: the files
# in the folder, one notification each that opens the file, the type set,
# the settings file and a CLI that ends being started again.
#
#   sh tests/taildrop-test.sh
set -u
here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/taildrop-test.XXXXXX")
receiver=
trap 'stop_receiver; [ -n "${KEEP:-}" ] || rm -rf "$work"' EXIT
mkdir -p "$work/bin" "$work/fake" "$work/state" "$work/home" "$work/data/rtailscale"
: >"$work/data/rtailscale/taildrop-icon.png"
cp "$here/packaging/taildrop-receive" "$work/bin/"
chmod +x "$work/bin/taildrop-receive"

# tailscale: for "file get DIR", writes the files listed in FAKE/inbox
# (NAME<TAB>CONTENT per line; CONTENT @N: N zero bytes) into DIR the way the CLI does - "a (1).txt"
# when a.txt is taken - prints the lines it prints, then waits for more:
# each round reads FAKE/inbox.N. FAKE/exit makes it end (the receiver must
# start it again).
cat >"$work/bin/tailscale" <<'X'
#!/bin/sh
f=FAKE
echo "$*" >>$f/cli-args
echo "GOMAXPROCS=${GOMAXPROCS:-}" >>$f/cli-args
for dir; do :; done
round=0
while :; do
	if [ -f $f/exit ]; then rm -f $f/exit; echo "cli exit" >>$f/events; exit 3; fi
	if [ -f $f/inbox.$round ]; then
		n=0
		while IFS='	' read -r name content; do
			target=$dir/$name
			i=1
			while [ -e "$target" ]; do
				target=$dir/${name%.*}" ($i)".${name##*.}
				i=$((i + 1))
			done
			case $content in
				@*) head -c "${content#@}" /dev/zero >"$target" ;;
				*) printf '%s' "$content" >"$target" ;;
			esac
			size=$(wc -c <"$target" | tr -d ' ')
			[ $n = 0 ] && printf 'waiting for file...'
			echo "2026/01/02 03:04:05 Haiku LocalAPI client: dialing \"x.sock\""
			echo "wrote $name as $target ($size bytes)"
			n=$((n + 1))
		done <$f/inbox.$round
		echo "moved $n/$n files"
		round=$((round + 1))
		echo "getting WaitingFiles: Failed to connect to local Tailscale daemon"
		echo "getting WaitingFiles: Failed to connect to local Tailscale daemon"
	fi
	sleep 1
done
X
cat >"$work/fake/notify" <<'X'
#!/bin/sh
line=
for a; do line="$line[$a]"; done
echo "$line" >>FAKE/notify.log
X
cat >"$work/fake/mimeset" <<'X'
#!/bin/sh
echo "$*" >>FAKE/mimeset.log
X
cat >"$work/fake/locale" <<'X'
#!/bin/sh
cat FAKE/language 2>/dev/null || echo en
X
cat >"$work/fake/finddir" <<'X'
#!/bin/sh
echo FAKEHOME
X
for f in bin/tailscale fake/notify fake/mimeset fake/locale fake/finddir; do
	sed -i.bak -e "s#FAKEHOME#$work/home#g" -e "s#FAKE#$work/fake#g" "$work/$f"
	rm -f "$work/$f.bak"
	chmod +x "$work/$f"
done

failures=0
check() {
	if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: expected [$2], got [$3]"; failures=$((failures + 1)); fi
}
wait_for() {   # wait_for SECONDS COMMAND...
	n=$1
	shift
	while [ "$n" -gt 0 ]; do
		"$@" && return 0
		sleep 1
		n=$((n - 1))
	done
	return 1
}
lines() { if [ -f "$1" ]; then wc -l <"$1" | tr -d ' '; else echo 0; fi; }
at_least() { [ "$(lines "$1")" -ge "$2" ]; }   # at_least FILE N
start_receiver() {
	PATH="$work/fake:$PATH" TS_STATE_DIR="$work/state" TS_LOCK_DIR="$work/lock" \
		TS_RETRY=1 "$work/bin/taildrop-receive" &
	receiver=$!
}
stop_receiver() {
	[ -n "$receiver" ] || return 0
	kill -TERM "$receiver" 2>/dev/null
	wait "$receiver" 2>/dev/null
	receiver=
}

# 1. Default folder ~/Downloads, made when missing; plain and odd names.
printf 'notes.txt\thello\nphoto (1).jpg\tjpegdata\n사진 2.png\tpng\n' >"$work/fake/inbox.0"
start_receiver
wait_for 15 at_least "$work/fake/notify.log" 3
dl=$work/home/Downloads
check "folder made" yes "$([ -d "$dl" ] && echo yes)"
check "file 1" hello "$(cat "$dl/notes.txt" 2>/dev/null)"
check "file 2" jpegdata "$(cat "$dl/photo (1).jpg" 2>/dev/null)"
check "file 3" png "$(cat "$dl/사진 2.png" 2>/dev/null)"
check "three notifications" 3 "$(lines "$work/fake/notify.log")"
check "notification opens the file" 1 \
	"$(grep -c -F "[--onClickFile][$dl/photo (1).jpg]" "$work/fake/notify.log")"
check "notification text" 1 "$(grep -c -F '[Received notes.txt (5 bytes).]' "$work/fake/notify.log")"
check "notification icon" 3 "$(grep -c -e '\[--icon\]\[[^]]*/bin/\.\./data/rtailscale/taildrop-icon\.png\]' "$work/fake/notify.log")"
check "notification title and group" 3 "$(grep -c -F '[--group][R Tailscale][--title][Taildrop]' "$work/fake/notify.log")"
check "types set" 3 "$(lines "$work/fake/mimeset.log")"
check "rename on conflict" "--loop --verbose --conflict=rename" \
	"$(sed -n 1p "$work/fake/cli-args" | grep -o -e '--loop --verbose --conflict=rename')"
check "one P for the CLI" GOMAXPROCS=1 "$(sed -n 2p "$work/fake/cli-args")"
check "error logged once" 1 "$(grep -c 'Failed to connect' "$work/state/taildrop.log")"
check "32-bit dial lines dropped" 0 "$(grep -c 'LocalAPI client' "$work/state/taildrop.log")"

# 2. A second copy exits at once and changes nothing.
PATH="$work/fake:$PATH" TS_STATE_DIR="$work/state" TS_LOCK_DIR="$work/lock" \
	"$work/bin/taildrop-receive"
check "second copy exits" 0 "$?"
check "still one CLI" 2 "$(lines "$work/fake/cli-args")"

# 3. A name that is taken gets a number; the notification names that file.
printf 'notes.txt\tagain\nvideo.mp4\t@3500000\n' >"$work/fake/inbox.1"
wait_for 15 at_least "$work/fake/notify.log" 5
check "numbered copy" again "$(cat "$dl/notes (1).txt" 2>/dev/null)"
check "notification for the copy" 1 "$(grep -c -F "[--onClickFile][$dl/notes (1).txt]" "$work/fake/notify.log")"
check "size in MB" 1 "$(grep -c -F '[Received video.mp4 (3.3 MB).]' "$work/fake/notify.log")"

# 4. The CLI ends: it is started again.
: >"$work/fake/exit"
wait_for 15 at_least "$work/fake/cli-args" 4
check "CLI started again" 4 "$(lines "$work/fake/cli-args")"
stop_receiver
check "stopped: lock gone" no "$([ -d "$work/lock" ] && echo yes || echo no)"
sleep 1
check "stopped: no CLI left" 0 "$(ps -A -o command= | grep -v grep | grep -c -F "$work/bin/tailscale ")"

# 5. The settings file (~/ form), and Korean.
rm -f "$work/fake/inbox."* "$work/fake/notify.log"
echo "~/Shared drops/" >"$work/state/taildrop-folder"
echo ko >"$work/fake/language"
printf 'report.pdf\t%s\n' "$(awk 'BEGIN { for (i = 0; i < 2048; i++) printf "x" }')" \
	>"$work/fake/inbox.0"
start_receiver
wait_for 15 at_least "$work/fake/notify.log" 1
check "settings folder" yes "$([ -f "$work/home/Shared drops/report.pdf" ] && echo yes)"
check "Korean text" 1 "$(grep -c -F '[report.pdf (2.0 KB) 파일을 받았습니다.]' "$work/fake/notify.log")"
stop_receiver

if [ $failures = 0 ]; then echo "all passed"; else echo "$failures failed"; exit 1; fi
