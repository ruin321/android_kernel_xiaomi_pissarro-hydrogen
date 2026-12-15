#!/system/bin/sh
# 安装时：给脚本权限，顺手把 v1 的现场备份掉（v1 用增量接口，和 v2 不兼容）

ui_print "- Hydrogen UID Hide v2"
ui_print "- 通道：/proc/uid_hide（需要 uid_hide v2 内核）"

if [ -f /data/adb/service.d/zz_uid_hide.sh ]; then
	ui_print "- 发现 v1 脚本，备份为 zz_uid_hide.sh.bak"
	mv -f /data/adb/service.d/zz_uid_hide.sh /data/adb/service.d/zz_uid_hide.sh.bak
fi
if [ -f /data/adb/uid_hide.conf ]; then
	ui_print "- 发现 v1 名单，备份为 uid_hide.conf.v1.bak"
	mv -f /data/adb/uid_hide.conf /data/adb/uid_hide.conf.v1.bak
fi

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/uidhide" 0 0 0755
set_perm "$MODPATH/service.sh" 0 0 0755

ui_print "- 编辑 $MODPATH/config.conf 后用 uidhide apply 生效"