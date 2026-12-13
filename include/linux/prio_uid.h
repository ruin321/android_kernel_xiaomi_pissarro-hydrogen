/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_PRIO_UID_H
#define _LINUX_PRIO_UID_H

#include <linux/types.h>

#define PRIO_UID_APP_MIN	10000
#define PRIO_UID_ISOLATED_MIN	90000
#define PRIO_UID_PER_USER	100000
#define PRIO_UID_MAX		PRIO_UID_PER_USER

/*
 * getpriority(PRIO_USER, uid), setpriority(PRIO_USER, uid) and the
 * IOPRIO_WHO_USER forms of ioprio_{get,set} all answer the question "does
 * this uid still own a task?" by calling find_user() and then walking the
 * global task list.  That path does not care whether the uid is visible in
 * /proc, so it also answers for uids whose tasks are deliberately hidden.
 *
 * prio_uid_check() closes two holes:
 *
 *  - A uid marked hidden from userspace (/proc/prio_uid_hidden) answers
 *    -EPERM no matter who asks, sandboxed or not.  That is the "this uid may
 *    exist, you are not allowed to look at it" answer a fgetpriority-style
 *    hook gives, instead of the "no such uid" one.
 *
 *  - A caller running under a seccomp filter is sandboxed and has no business
 *    enumerating other applications' uids, so a foreign application uid
 *    behaves exactly like an uid that owns no task at all: -ESRCH.
 *
 * Asking about your own uid is never filtered, and neither is an unfiltered
 * caller asking about an uid that is not hidden.
 *
 * Callers only reach this from inside tasklist_lock or rcu_read_lock, so
 * nothing below may sleep.
 */
int prio_uid_check(int who);
bool prio_uid_is_hidden(int uid);
void prio_uid_set_hidden(int uid, bool on);
void prio_uid_clear_hidden(void);

#endif /* _LINUX_PRIO_UID_H */