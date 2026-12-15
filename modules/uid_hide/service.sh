#!/system/bin/sh
# 开机把 config.conf 下发进内核；内核没带 uid_hide 时静默退出。
MODDIR=${0%/*}

i=0
while [ "$(getprop sys.boot_completed)" != "1" ] && [ $i -lt 150 ]; do
	sleep 2
	i=$((i + 1))
done
sleep 3

[ -e /proc/uid_hide ] || exit 0
sh "$MODDIR/uidhide" apply >/dev/null 2>&1