// SPDX-License-Identifier: GPL-2.0
/*
 * prio_uid: keep getpriority()/setpriority(PRIO_USER) and the
 * IOPRIO_WHO_USER forms of ioprio_{get,set} from leaking whether a hidden
 * application uid currently owns a task.
 *
 * The hidden list is fed from userspace through /proc/prio_uid_hidden, which
 * is root-only (0600) :
 *
 *   echo 10123            > /proc/prio_uid_hidden   # hide uid 10123
 *   echo +10123           > /proc/prio_uid_hidden   # same thing
 *   echo -10123           > /proc/prio_uid_hidden   # unhide it again
 *   echo clear            > /proc/prio_uid_hidden   # drop the whole list
 *   cat  /proc/prio_uid_hidden                      # show the list
 *
 * Several tokens can be written at once, separated by spaces, tabs, commas
 * or newlines.
 */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/bitmap.h>
#include <linux/cred.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/seccomp.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/user_namespace.h>
#include <linux/prio_uid.h>

static DECLARE_BITMAP(prio_uid_hidden, PRIO_UID_MAX);

bool prio_uid_is_hidden(int uid)
{
	if (uid < PRIO_UID_APP_MIN || uid >= PRIO_UID_MAX)
		return false;

	return test_bit(uid, prio_uid_hidden);
}

void prio_uid_set_hidden(int uid, bool on)
{
	if (uid < 0 || uid >= PRIO_UID_MAX)
		return;

	if (on)
		set_bit(uid, prio_uid_hidden);
	else
		clear_bit(uid, prio_uid_hidden);
}

void prio_uid_clear_hidden(void)
{
	bitmap_zero(prio_uid_hidden, PRIO_UID_MAX);
}

/*
 * Called with tasklist_lock (or rcu_read_lock) held: no sleeping, no
 * allocation, plain arithmetic on the current credentials and one atomic
 * bitmap probe.
 */
int prio_uid_check(int who)
{
	struct user_namespace *ns;
	kuid_t host;
	int cuid = __kuid_val(current_uid());
	int wid = who;

	/* only application uids are of interest, on either side */
	if (cuid < PRIO_UID_APP_MIN || wid < PRIO_UID_APP_MIN)
		return 0;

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
	if (cuid == wid)
		return 0;

	/* a hidden uid never answers, sandboxed caller or not */
	if (prio_uid_is_hidden(wid))
		return -EPERM;

	/* only sandboxed callers get the "no such uid" treatment */
	if (test_thread_flag(TIF_SECCOMP))
		return -ESRCH;

	return 0;
}

static int prio_uid_show(struct seq_file *m, void *v)
{
	unsigned int uid;

	for (uid = find_first_bit(prio_uid_hidden, PRIO_UID_MAX);
	     uid < PRIO_UID_MAX;
	     uid = find_next_bit(prio_uid_hidden, PRIO_UID_MAX, uid + 1))
		seq_printf(m, "%u\n", uid);

	return 0;
}

static int prio_uid_open(struct inode *inode, struct file *file)
{
	return single_open(file, prio_uid_show, NULL);
}

static ssize_t prio_uid_write(struct file *file, const char __user *ubuf,
			      size_t count, loff_t *ppos)
{
	char buf[128];
	char *p, *tok;
	int uid;

	if (count == 0 || count >= sizeof(buf))
		return -EINVAL;

	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;

	buf[count] = '\0';
	p = buf;

	while ((tok = strsep(&p, " \t\r\n,")) != NULL) {
		if (!*tok)
			continue;

		if (!strcmp(tok, "clear")) {
			prio_uid_clear_hidden();
			continue;
		}

		if (*tok == '+' || *tok == '-') {
			int on = (*tok == '+');

			if (kstrtoint(tok + 1, 10, &uid))
				return -EINVAL;
			prio_uid_set_hidden(uid, on);
			continue;
		}

		if (kstrtoint(tok, 10, &uid))
			return -EINVAL;
		prio_uid_set_hidden(uid, true);
	}

	return count;
}

static const struct file_operations prio_uid_fops = {
	.open		= prio_uid_open,
	.read		= seq_read,
	.write		= prio_uid_write,
	.llseek		= seq_lseek,
	.release	= single_release,
};

static int __init prio_uid_init(void)
{
	if (!proc_create("prio_uid_hidden", 0600, NULL, &prio_uid_fops))
		pr_warn("prio_uid: cannot create /proc/prio_uid_hidden\n");

	return 0;
}
late_initcall(prio_uid_init);