// SPDX-License-Identifier: GPL-2.0
/*
 * uid hide —— 让 app 侧看不到指定 uid 的进程。
 *
 * 目的：包被隐藏（HMA / SUSFS）之后，进程还活着，检测器就绕开包名直接
 *       枚举 /proc，按 uid 把"有进程却没包"的组合当证据。这里在 /proc
 *       的目录枚举（proc_pid_readdir）和 <pid> 查表（proc_pid_lookup）
 *       两处把目标 uid 的进程直接抹掉，让"枚举"这一步拿不到任何东西。
 *
 * 只对非特权调用者生效：调用者 euid < 10000（root / shell / system_server
 * / zygote 等）时完全不干预，否则 adb、AMS、Zygote 会立刻出问题。
 * 另外调用者自己的 uid 永远放行，app 内部的 ps 之类的自省不会受影响。
 *
 * 控制接口 /proc/uid_hide（0600，root 可写）：
 *   echo "+10341"           追加一个 uid
 *   echo "-10341"           移除一个 uid
 *   echo "10341 10342"      等价于逐个 "+"
 *   echo "clear"            清空列表（开关保持）
 *   echo "off" / "on"       关闭 / 打开过滤（关闭时列表保留）
 *   cat  /proc/uid_hide     查看开关与当前列表
 */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/bitmap.h>
#include <linux/sched.h>
#include <linux/cred.h>
#include <linux/uid_hide.h>

/* 只允许藏普通应用区间的 uid；system/root 段永远不藏 */
#define UID_HIDE_MIN	10000U
#define UID_HIDE_MAX	65535U
#define UID_HIDE_NR	(UID_HIDE_MAX + 1)

static DECLARE_BITMAP(uid_hide_map, UID_HIDE_NR);
static bool uid_hide_on = true;
static DEFINE_MUTEX(uid_hide_lock);

bool uid_hide_uid_hidden(kuid_t uid)
{
	unsigned int caller = __kuid_val(current_euid());
	unsigned int target = __kuid_val(uid);

	if (likely(!uid_hide_on))
		return false;

	/* 特权调用者（root、shell、system、zygote…）永远看得见 */
	if (caller < UID_HIDE_MIN)
		return false;

	/* 自己看自己永远放行：app 内部的 ps / 进程自省不能瞎 */
	if (caller == target)
		return false;

	if (target < UID_HIDE_MIN || target > UID_HIDE_MAX)
		return false;

	return test_bit(target, uid_hide_map);
}

static int uid_hide_show(struct seq_file *m, void *v)
{
	unsigned long uid;
	bool first = true;

	seq_printf(m, "enabled %d\n", uid_hide_on ? 1 : 0);
	seq_puts(m, "uids");
	for_each_set_bit(uid, uid_hide_map, UID_HIDE_NR) {
		seq_printf(m, "%s%lu", first ? " " : ",", uid);
		first = false;
	}
	seq_putc(m, '\n');

	return 0;
}

static int uid_hide_open(struct inode *inode, struct file *file)
{
	return single_open(file, uid_hide_show, NULL);
}

static ssize_t uid_hide_write(struct file *file, const char __user *ubuf,
			      size_t count, loff_t *ppos)
{
	char buf[256];
	char *p, *tok;
	int ret = count;

	if (count == 0)
		return 0;
	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	mutex_lock(&uid_hide_lock);
	p = buf;
	while ((tok = strsep(&p, " \t\r\n,")) != NULL) {
		if (!*tok)
			continue;

		if (!strcmp(tok, "on")) {
			uid_hide_on = true;
		} else if (!strcmp(tok, "off")) {
			uid_hide_on = false;
		} else if (!strcmp(tok, "clear")) {
			bitmap_zero(uid_hide_map, UID_HIDE_NR);
		} else if (tok[0] == '+' || tok[0] == '-' ||
			   (tok[0] >= '0' && tok[0] <= '9')) {
			bool add = true;
			char *num = tok;
			char *end = NULL;
			unsigned long uid;

			if (tok[0] == '+') {
				num = tok + 1;
			} else if (tok[0] == '-') {
				num = tok + 1;
				add = false;
			}
			uid = simple_strtoul(num, &end, 10);
			if (!*num || (end && *end) ||
			    uid < UID_HIDE_MIN || uid > UID_HIDE_MAX) {
				ret = -EINVAL;
				break;
			}
			if (add)
				set_bit(uid, uid_hide_map);
			else
				clear_bit(uid, uid_hide_map);
		} else {
			ret = -EINVAL;
			break;
		}
	}
	mutex_unlock(&uid_hide_lock);

	return ret;
}

static const struct file_operations uid_hide_fops = {
	.open		= uid_hide_open,
	.read		= seq_read,
	.llseek		= seq_lseek,
	.release	= single_release,
	.write		= uid_hide_write,
};

static int __init uid_hide_init(void)
{
	if (!proc_create("uid_hide", 0600, NULL, &uid_hide_fops))
		pr_warn("uid_hide: failed to create /proc/uid_hide\n");

	return 0;
}
late_initcall(uid_hide_init);