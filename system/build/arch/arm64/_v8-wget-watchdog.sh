#!/usr/bin/env bash
# Temporary watchdog: debootstrap's wget has no timeout and WSL NAT can leave it SYN-SENT.
while true; do
    for pid in $(pgrep -x wget 2>/dev/null); do
        state=$(ss -tnp 2>/dev/null | grep "pid=$pid," | awk '{print $1}' | head -1)
        if [ "$state" = "SYN-SENT" ]; then
            et=$(ps -o etimes= -p "$pid" 2>/dev/null | tr -d ' ')
            if [ -n "$et" ] && [ "$et" -ge 12 ]; then
                echo "$(date -Is) killing stuck wget pid=$pid (SYN-SENT ${et}s)"
                kill "$pid" 2>/dev/null || true
            fi
        fi
    done
    sleep 4
done
