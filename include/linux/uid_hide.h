/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_UID_HIDE_H
#define _LINUX_UID_HIDE_H

#include <linux/types.h>
#include <linux/uidgid.h>

/*
 * 对非特权调用者隐藏指定 uid 的进程（只作用于 /proc 的目录枚举与 <pid> 查找）。
 * 返回 true 表示当前调用者不该看到这个 uid 的进程。
 */
bool uid_hide_uid_hidden(kuid_t uid);

#endif /* _LINUX_UID_HIDE_H */