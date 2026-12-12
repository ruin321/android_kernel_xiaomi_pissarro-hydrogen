/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_PRIO_UID_H
#define _LINUX_PRIO_UID_H

#include <linux/cred.h>
#include <linux/sched.h>
#include <linux/seccomp.h>
#include <linux/user_namespace.h>

#define PRIO_UID_APP_MIN	10000
#define PRIO_UID_ISOLATED_MIN	90000
#define PRIO_UID_PER_USER	100000

/*
 * getpriority(PRIO_USER, uid), setpriority(PRIO_USER, uid) and the
 * IOPRIO_WHO_USER forms of ioprio_{get,set} all answer the question "does
 * this uid still own a task?" by calling find_user() and then walking the
 * global task list.  That path does not care whether the uid is visible in
 * /proc, so it also answers for uids whose tasks are deliberately hidden.
 *
 * A caller running under a seccomp filter is sandboxed and has no business
 * enumerating other applications' uids this way, so let the lookup behave
 * exactly like it does for a uid that owns no task at all: find_user()
 * fails and the syscall reports -ESRCH.
 *
 * Callers only reach this from inside tasklist_lock, so it must not sleep;
 * everything below is plain arithmetic on the current credentials.
 */
static __always_inline bool prio_uid_filter(int who)
{
	struct user_namespace *ns;
	kuid_t host;
	int cuid = __kuid_val(current_uid());
	int wid = who;

	/* only sandboxed callers are filtered */
	if (likely(!test_thread_flag(TIF_SECCOMP)))
		return false;

	/* only application uids are of interest, on either side */
	if (cuid < PRIO_UID_APP_MIN || wid < PRIO_UID_APP_MIN)
		return false;

	if (cuid >= PRIO_UID_PER_USER)
		cuid %= PRIO_UID_PER_USER;
	if (wid >= PRIO_UID_PER_USER)
		wid %= PRIO_UID_PER_USER;

	/*
	 * An isolated process living in a private user namespace queries the
	 * namespace-relative uid 0, which has to be resolved back to the uid
	 * that owns it on the host before the comparison means anything.
	 */
	ns = current_cred()->user_ns;
	if (unlikely(ns != &init_user_ns)) {
		if (cuid >= PRIO_UID_ISOLATED_MIN) {
			host = make_kuid(ns, 0);
			if (uid_valid(host))
				cuid = from_kuid(&init_user_ns, host);
		}
		if (wid >= PRIO_UID_ISOLATED_MIN) {
			host = make_kuid(ns, 0);
			if (uid_valid(host))
				wid = from_kuid(&init_user_ns, host);
		}
	}

	/* asking about yourself is always allowed */
	return cuid != wid;
}

#endif /* _LINUX_PRIO_UID_H */