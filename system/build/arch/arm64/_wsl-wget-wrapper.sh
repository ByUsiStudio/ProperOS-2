#!/bin/bash
# Temporary WSL build helper: route wget downloads through Windows curl interop,
# because WSL NAT connections to some mirrors intermittently stick in SYN-SENT.
out=""
url=""
while [ $# -gt 0 ]; do
    case "$1" in
        -O) out="$2"; shift 2 ;;
        -O*) out="${1#-O}"; shift ;;
        -U|--user-agent|--header|-t|--tries|--timeout|--waitretry|--connect-timeout)
            shift 2 ;;
        -*) shift ;;
        *) url="$1"; shift ;;
    esac
done
[ -n "$url" ] || exit 2
if [ -n "$out" ]; then
    /mnt/c/Windows/System32/curl.exe -fsSL --retry 8 --retry-delay 1 \
        --connect-timeout 15 "$url" </dev/null > "$out"
else
    /mnt/c/Windows/System32/curl.exe -fsSL --retry 8 --retry-delay 1 \
        --connect-timeout 15 "$url" </dev/null
fi
