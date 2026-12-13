#!/usr/bin/env bash
#
# Check (and optionally fix) a Linux system for running Ardour with low
# latency through PipeWire. Every change is shown and asked for first;
# answering anything but "y" skips it.
#
#   tools/realtime-check.sh           check, then offer fixes
#   tools/realtime-check.sh --check   check only, change nothing
#
# Fixes that need root run through sudo. Group and limit changes take
# effect at the next login; kernel options at the next reboot.

set -u

CHECK_ONLY=0
[ "${1:-}" = "--check" ] && CHECK_ONLY=1

LIMITS_FILE=/etc/security/limits.d/95-ardour-memlock.conf
SYSCTL_FILE=/etc/sysctl.d/90-ardour-audio.conf
GRUB_FILE=/etc/default/grub.d/90-ardour-realtime.cfg
GRUB_OPTS="preempt=full threadirqs"
ARTURIA_USB_VENDOR=1c75

if [ -t 1 ]; then
	B=$'\e[1m' G=$'\e[32m' Y=$'\e[33m' R=$'\e[31m' D=$'\e[2m' N=$'\e[0m'
else
	B= G= Y= R= D= N=
fi

NEED_RELOGIN=0
NEED_REBOOT=0
ISSUES=0

section() { printf '\n%s%s%s\n' "$B" "$1" "$N"; }
ok()      { printf '  %s✓%s %s\n' "$G" "$N" "$1"; }
info()    { printf '  %s·%s %s\n' "$D" "$N" "$1"; }
warn()    { printf '  %s!%s %s\n' "$Y" "$N" "$1"; ISSUES=$((ISSUES + 1)); }
bad()     { printf '  %s✗%s %s\n' "$R" "$N" "$1"; ISSUES=$((ISSUES + 1)); }

# offer "question" command...: show the command, ask, run it on "y".
# Returns 0 only if it ran and succeeded.
offer() {
	local question=$1; shift
	if [ "$1" = sh ] && [ "$2" = -c ]; then
		printf '    %sfix:%s %s\n' "$D" "$N" "$3"
	else
		printf '    %sfix:%s %s\n' "$D" "$N" "$*"
	fi
	[ "$CHECK_ONLY" = 1 ] && return 1
	if [ ! -r /dev/tty ]; then
		return 1
	fi
	local answer
	read -r -p "    $question [y/N] " answer < /dev/tty || return 1
	case "$answer" in
		y|Y|yes|YES) ;;
		*) echo "    skipped"; return 1 ;;
	esac
	if "$@"; then
		printf '    %sdone%s\n' "$G" "$N"
		return 0
	fi
	printf '    %sfailed%s\n' "$R" "$N"
	return 1
}

# write_root_file path content: write a file as root.
write_root_file() {
	printf '%s\n' "$2" | sudo tee "$1" > /dev/null
}

in_group_db()      { id -nG "$USER" | tr ' ' '\n' | grep -qx "$1"; }
in_group_session() { id -nG | tr ' ' '\n' | grep -qx "$1"; }

# limit_configured group item value: is "@group - item value" set in limits?
limit_configured() {
	grep -hsE "^[[:space:]]*@$1[[:space:]]+[-a-z]+[[:space:]]+$2[[:space:]]+$3" \
		/etc/security/limits.conf /etc/security/limits.d/*.conf > /dev/null
}

# ---------------------------------------------------------------------------
section "System"
info "CPU: $(sed -n 's/^model name[[:space:]]*: //p' /proc/cpuinfo | head -1), $(nproc) threads"
info "Kernel: $(uname -r) ($(uname -v | grep -oE 'PREEMPT[_A-Z]*' | head -1))"

RAM_KB=$(awk '/^MemTotal/ {print $2}' /proc/meminfo)
AVAIL_KB=$(awk '/^MemAvailable/ {print $2}' /proc/meminfo)
SWAP_TOTAL_KB=$(awk '/^SwapTotal/ {print $2}' /proc/meminfo)
SWAP_FREE_KB=$(awk '/^SwapFree/ {print $2}' /proc/meminfo)
SWAP_USED_KB=$((SWAP_TOTAL_KB - SWAP_FREE_KB))
gib() { awk -v k="$1" 'BEGIN { printf "%.1f GiB", k / 1048576 }'; }

info "RAM: $(gib "$RAM_KB") total, $(gib "$AVAIL_KB") available; swap used $(gib "$SWAP_USED_KB") of $(gib "$SWAP_TOTAL_KB")"
if [ "$AVAIL_KB" -lt 2097152 ]; then
	warn "Less than 2 GiB of memory free. Close heavy apps before recording. Largest now:"
	ps -eo rss=,comm= --sort=-rss | head -3 | while read -r rss cmd; do
		info "    $cmd ($(gib "$rss"))"
	done
fi

HOME_FREE=$(df -h --output=avail "$HOME" | tail -1 | tr -d ' ')
info "Free space in $HOME: $HOME_FREE"

# ---------------------------------------------------------------------------
section "PipeWire and JACK"
if systemctl --user is-active --quiet pipewire 2>/dev/null; then
	ok "PipeWire is running"
else
	bad "PipeWire is not running for this user"
fi

if command -v pw-jack > /dev/null; then
	ok "pipewire-jack is installed (Ardour's JACK option can use PipeWire)"
else
	bad "pipewire-jack is not installed"
	offer "Install pipewire-jack?" sudo apt install pipewire-jack
fi

if command -v pw-metadata > /dev/null; then
	q=$(pw-metadata -n settings 0 clock.quantum 2>/dev/null | sed -n "s/.*value:'\([0-9]*\)'.*/\1/p")
	r=$(pw-metadata -n settings 0 clock.rate 2>/dev/null | sed -n "s/.*value:'\([0-9]*\)'.*/\1/p")
	[ -n "$q" ] && info "PipeWire default buffer: $q samples at $r Hz (make run asks for its own, 512 by default)"
fi

# ---------------------------------------------------------------------------
section "Realtime priority and locked memory"
if in_group_session pipewire; then
	ok "You are in the pipewire group"
elif in_group_db pipewire; then
	warn "You were added to the pipewire group, but this login session predates it"
	NEED_RELOGIN=1
else
	bad "You are not in the pipewire group (it grants realtime priority)"
	if offer "Add $USER to the pipewire group?" sudo usermod -aG pipewire "$USER"; then
		NEED_RELOGIN=1
	fi
fi

RTPRIO=$(ulimit -r)
if [ "$RTPRIO" = unlimited ] || [ "$RTPRIO" -ge 70 ]; then
	ok "Realtime priority limit: $RTPRIO"
elif limit_configured pipewire rtprio '[0-9]+'; then
	warn "Realtime priority limit is $RTPRIO now; it will rise after you log out and back in"
	NEED_RELOGIN=1
else
	bad "Realtime priority limit is $RTPRIO, and nothing grants it to the pipewire group"
	if offer "Allow realtime priority 95 for the pipewire group?" \
		write_root_file /etc/security/limits.d/95-ardour-rtprio.conf '@pipewire - rtprio 95'; then
		NEED_RELOGIN=1
	fi
fi

# Ardour warns when the locked-memory limit is under 75% of RAM.
MEMLOCK=$(ulimit -l)
if [ "$MEMLOCK" = unlimited ] || [ "$MEMLOCK" -ge $((RAM_KB * 3 / 4)) ]; then
	ok "Locked-memory limit: $MEMLOCK"
elif limit_configured pipewire memlock unlimited; then
	warn "Locked-memory limit is ${MEMLOCK} KB now; it becomes unlimited after you log out and back in"
	NEED_RELOGIN=1
else
	bad "Locked-memory limit is ${MEMLOCK} KB; Ardour shows a warning below 75% of RAM"
	if offer "Set an unlimited locked-memory limit for the pipewire group ($LIMITS_FILE)?" \
		write_root_file "$LIMITS_FILE" '@pipewire - memlock unlimited'; then
		NEED_RELOGIN=1
	fi
fi

# ---------------------------------------------------------------------------
section "Kernel"
KVER=$(uname -v)
if echo "$KVER" | grep -q PREEMPT_RT; then
	ok "Realtime (PREEMPT_RT) kernel"
elif grep -qw 'preempt=full' /proc/cmdline; then
	ok "Full preemption is on (preempt=full)"
elif echo "$KVER" | grep -q PREEMPT_DYNAMIC; then
	warn "Kernel runs in its default preemption mode; preempt=full and threadirqs lower audio latency"
	if [ -d /etc/default/grub.d ] || [ -f /etc/default/grub ]; then
		if offer "Add '$GRUB_OPTS' to the kernel options ($GRUB_FILE) and run update-grub?" \
			sh -c "sudo mkdir -p /etc/default/grub.d && printf '%s\n' 'GRUB_CMDLINE_LINUX_DEFAULT=\"\$GRUB_CMDLINE_LINUX_DEFAULT $GRUB_OPTS\"' | sudo tee $GRUB_FILE > /dev/null && sudo update-grub"; then
			NEED_REBOOT=1
		fi
	fi
else
	info "Kernel preemption mode could not be changed at boot; consider a lowlatency or RT kernel"
fi

SWAPPINESS=$(cat /proc/sys/vm/swappiness)
if [ "$SWAPPINESS" -le 10 ]; then
	ok "Swappiness: $SWAPPINESS"
else
	warn "Swappiness is $SWAPPINESS; a lower value keeps audio buffers out of swap"
	offer "Set vm.swappiness=10 now and at boot ($SYSCTL_FILE)?" \
		sh -c "printf 'vm.swappiness = 10\n' | sudo tee $SYSCTL_FILE > /dev/null && sudo sysctl -q -w vm.swappiness=10"
fi

# ---------------------------------------------------------------------------
section "CPU power"
EPP_FILE=/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
GOV=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || echo unknown)
if [ -r "$EPP_FILE" ]; then
	EPP=$(cat "$EPP_FILE")
	if [ "$EPP" = performance ]; then
		ok "CPU energy preference: performance"
	else
		warn "CPU energy preference is '$EPP' (governor: $GOV); slow clock ramp-up can cause dropouts"
		info "  'performance' runs hotter and drains battery faster; it lasts until reboot"
		offer "Set the CPU energy preference to performance until reboot?" \
			sh -c 'for f in /sys/devices/system/cpu/cpu*/cpufreq/energy_performance_preference; do echo performance | sudo tee "$f" > /dev/null; done'
	fi
else
	info "CPU governor: $GOV"
fi

# ---------------------------------------------------------------------------
section "Devices"
if lsusb 2>/dev/null | grep -qi "ID $ARTURIA_USB_VENDOR:"; then
	ok "Arturia device connected: $(lsusb | grep -i "ID $ARTURIA_USB_VENDOR:" | sed 's/.*ID [0-9a-f:]* //' | head -1)"
else
	info "No Arturia USB device connected (plug the MiniLab 3 in before starting Ardour)"
fi

# ---------------------------------------------------------------------------
section "Summary"
if [ "$ISSUES" = 0 ]; then
	ok "Nothing to change"
else
	info "$ISSUES item(s) flagged above"
fi
if [ "$NEED_RELOGIN" = 1 ]; then
	since=$(ps -o lstart= -p "$(pgrep -u "$USER" -o -x gnome-shell || pgrep -u "$USER" -o systemd)" 2>/dev/null)
	warn "Log out of the desktop and back in (or reboot) for group and limit changes to apply"
	info "  A new terminal or locking the screen is not enough${since:+; this session started $since}"
fi
[ "$NEED_REBOOT" = 1 ] && warn "Reboot for the kernel options to apply"
[ "$CHECK_ONLY" = 1 ] && [ "$ISSUES" != 0 ] && info "Run 'make realtime' to apply fixes"
exit 0
