#!/bin/sh

bf01_clock_cs()
{
    read -r BF01_UPTIME BF01_IDLE < /proc/uptime || return 1
    BF01_NOW_CS=$((${BF01_UPTIME%.*} * 100 + 1${BF01_UPTIME#*.} - 100))
}

bf01_wait_until()
{
    bf01_clock_cs || return 1
    BF01_DEADLINE_CS=$((BF01_NOW_CS + $1 * 100))
    shift
    until "$@"; do
        bf01_clock_cs || return 1
        [ "$BF01_NOW_CS" -lt "$BF01_DEADLINE_CS" ] || return 1
        sleep 0.02 || sleep 1
    done
}

bf01_pid_gone()
{
    ! kill -0 "$1" 2>/dev/null
}
