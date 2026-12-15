// SPDX-License-Identifier: GPL-2.0
/*
 * uid hide v2 —— 按「谁看」决定「看不到谁」。
 *
 * v1 只有一个全局名单：所有 app 都看不到同一批 uid。v2 换成一张规则表，
 * 规则只有三种形状（caller 或 target 为 0 表示通配）：
 *
 *   (0,      target)  所有 app 都看不到这个 uid        -> default 指令
 *   (caller, target)  只有 caller 看不到 target        -> hide 指令
 *   (caller, 0)       caller 谁都能看见（豁免）        -> show 指令
 *
 * 判定顺序：精确 hide > 精确 show（豁免）> 通配 default > 可见。
 *
 * 这条通道就是内核和模块之间的"总线"：/proc/uid_hide，模块把整份配置
 * 一次性写进来，内核原子换表，读的时候不受影响。
 *
 * 配置语法（一次 write 提交整份配置，<= 4096 字节；行/空格/逗号都算分隔）：
 *
 *   on | off                总开关，off 时一律可见（规则保留）
 *   clear                   清空已有规则
 *   default <uid> [uid...]  所有 app 都看不到这些 uid
 *   hide <caller> <uid...>  只有 caller 这个 uid 看不到后面的 uid
 *   show <caller>           这个 uid 的 app 谁都能看见（覆盖 default）
 *
 * 例：
 *   default 10341 10325
 *   hide 10262 10341
 *   show 10240
 *
 * cat /proc/uid_hide 会把当前配置按同样语法打出来，可直接改完再写回。
 *
 * 只对非特权调用者生效：调用者 euid < 10000（root / shell / system_server
 * / zygote）完全不干预；调用者自己的 uid 永远放行，app 内部的 ps 不受影响。
 */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/sched.h>
#include <linux/cred.h>
#include <linux/rcupdate.h>
#include <linux/uid_hide.h>

/* 只处理普通应用区间的 uid；system/root 段永远不藏 */
#define UID_HIDE_MIN		10000U
#define UID_HIDE_MAX		65535U

#define UID_HIDE_MAX_RULES	256
#define UID_HIDE_MAX_TEXT	4096

struct uid_hide_cfg {
	struct rcu_head rcu;
	bool on;
	unsigned int nr;
	u32 rule[UID_HIDE_MAX_RULES];	/* (caller << 16) | target */
};

static struct uid_hide_cfg *uid_hide_cur;
static DEFINE_MUTEX(uid_hide_lock);

static bool uid_hide_eval(const struct uid_hide_cfg *cfg,
			  unsigned int caller, unsigned int target)
{
	unsigned int i;
	u32 r, rc, rt;

	if (!cfg || !cfg->on)
		return false;

	/* 1) 精确规则：这个 app 看不到这个 uid */
	for (i = 0; i < cfg->nr; i++) {
		r = cfg->rule[i];
		rc = r >> 16;
		rt = r & 0xffff;
		if (rc == caller && rt == target)
			return true;
	}

	/* 2) 精确豁免：这个 app 谁都能看 */
	for (i = 0; i < cfg->nr; i++) {
		r = cfg->rule[i];
		if ((r >> 16) == caller && (r & 0xffff) == 0)
			return false;
	}

	/* 3) 全局规则：所有 app 都看不到这个 uid */
	for (i = 0; i < cfg->nr; i++) {
		r = cfg->rule[i];
		if ((r >> 16) == 0 && (r & 0xffff) == target)
			return true;
	}

	return false;
}

bool uid_hide_uid_hidden(kuid_t uid)
{
	struct uid_hide_cfg *cfg;
	unsigned int caller, target;
	bool ret;

	caller = __kuid_val(current_euid());
	target = __kuid_val(uid);

	/* 特权调用者永远看得见 */
	if (caller < UID_HIDE_MIN)
		return false;

	/* 自己看自己永远放行 */
	if (caller == target)
		return false;

	if (target < UID_HIDE_MIN || target > UID_HIDE_MAX)
		return false;

	rcu_read_lock();
	cfg = rcu_dereference(uid_hide_cur);
	ret = uid_hide_eval(cfg, caller, target);
	rcu_read_unlock();

	return ret;
}

static int uid_hide_add_rule(struct uid_hide_cfg *cfg,
			     unsigned int caller, unsigned int target)
{
	if (cfg->nr >= UID_HIDE_MAX_RULES)
		return -ENOSPC;

	cfg->rule[cfg->nr++] = (caller << 16) | target;
	return 0;
}

/* 写入路径支持 # 行注释：把注释整段抹成空格，再统一按分隔符切 */
static void uid_hide_strip_comments(char *s)
{
	while (*s) {
		if (*s == '#') {
			while (*s && *s != '\n')
				*s++ = ' ';
		} else {
			s++;
		}
	}
}

/* 返回 0 成功；-EINVAL 语法错；-ENOSPC 规则太多 */
static int uid_hide_parse(char *text, struct uid_hide_cfg *cfg)
{
	char *p = text, *tok, *end;
	unsigned int mode = 0;		/* 1=default 2=hide 3=show */
	unsigned int caller = 0;
	bool expect_caller = false;
	unsigned long v;
	int ret;

	while ((tok = strsep(&p, " \t\r\n,")) != NULL) {
		if (!*tok || *tok == '#')
			continue;

		if (!strcmp(tok, "on")) {
			cfg->on = true;
			continue;
		}
		if (!strcmp(tok, "off")) {
			cfg->on = false;
			continue;
		}
		if (!strcmp(tok, "clear")) {
			cfg->nr = 0;
			continue;
		}
		if (!strcmp(tok, "default")) {
			mode = 1;
			continue;
		}
		if (!strcmp(tok, "show")) {
			mode = 3;
			continue;
		}
		if (!strcmp(tok, "hide")) {
			mode = 2;
			caller = 0;
			expect_caller = true;
			continue;
		}

		v = simple_strtoul(tok, &end, 10);
		if (!end || *end)
			return -EINVAL;

		if (expect_caller) {
			if (v < UID_HIDE_MIN || v > UID_HIDE_MAX)
				return -EINVAL;
			caller = (unsigned int)v;
			expect_caller = false;
			continue;
		}

		if (v < UID_HIDE_MIN || v > UID_HIDE_MAX)
			return -EINVAL;

		switch (mode) {
		case 1:
			ret = uid_hide_add_rule(cfg, 0, (unsigned int)v);
			break;
		case 2:
			if (!caller)
				return -EINVAL;
			ret = uid_hide_add_rule(cfg, caller, (unsigned int)v);
			break;
		case 3:
			ret = uid_hide_add_rule(cfg, (unsigned int)v, 0);
			break;
		default:
			return -EINVAL;
		}
		if (ret)
			return ret;
	}

	if (expect_caller)	/* 写了 hide 却没跟 caller */
		return -EINVAL;

	return 0;
}

static int uid_hide_show(struct seq_file *m, void *v)
{
	struct uid_hide_cfg *cfg;
	unsigned int i;
	u32 r, rc, rt;

	mutex_lock(&uid_hide_lock);
	cfg = rcu_dereference_protected(uid_hide_cur,
					lockdep_is_held(&uid_hide_lock));

	seq_printf(m, "enabled %d\n", (cfg && cfg->on) ? 1 : 0);

	if (cfg) {
		seq_puts(m, "default");
		for (i = 0; i < cfg->nr; i++) {
			r = cfg->rule[i];
			if ((r >> 16) == 0 && (r & 0xffff))
				seq_printf(m, " %u", r & 0xffff);
		}
		seq_putc(m, '\n');

		seq_puts(m, "hide");
		for (i = 0; i < cfg->nr; i++) {
			r = cfg->rule[i];
			rc = r >> 16;
			rt = r & 0xffff;
			if (rc && rt)
				seq_printf(m, " %u:%u", rc, rt);
		}
		seq_putc(m, '\n');

		seq_puts(m, "show");
		for (i = 0; i < cfg->nr; i++) {
			r = cfg->rule[i];
			rc = r >> 16;
			if (rc && !(r & 0xffff))
				seq_printf(m, " %u", rc);
		}
		seq_putc(m, '\n');
	}
	mutex_unlock(&uid_hide_lock);

	return 0;
}

static int uid_hide_open(struct inode *inode, struct file *file)
{
	return single_open(file, uid_hide_show, NULL);
}

static ssize_t uid_hide_write(struct file *file, const char __user *ubuf,
			      size_t count, loff_t *ppos)
{
	struct uid_hide_cfg *cfg, *old;
	char *text;
	int ret;

	if (count == 0)
		return 0;
	if (count > UID_HIDE_MAX_TEXT)
		return -EINVAL;

	text = memdup_user_nul(ubuf, count);
	if (IS_ERR(text))
		return PTR_ERR(text);

	cfg = kzalloc(sizeof(*cfg), GFP_KERNEL);
	if (!cfg) {
		kfree(text);
		return -ENOMEM;
	}
	cfg->on = true;

	uid_hide_strip_comments(text);
	ret = uid_hide_parse(text, cfg);
	kfree(text);
	if (ret) {
		kfree(cfg);
		return ret;
	}

	mutex_lock(&uid_hide_lock);
	old = rcu_dereference_protected(uid_hide_cur,
					lockdep_is_held(&uid_hide_lock));
	rcu_assign_pointer(uid_hide_cur, cfg);
	mutex_unlock(&uid_hide_lock);

	if (old)
		kfree_rcu(old, rcu);

	return count;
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
	struct uid_hide_cfg *cfg;

	cfg = kzalloc(sizeof(*cfg), GFP_KERNEL);
	if (!cfg)
		return -ENOMEM;

	cfg->on = true;
	cfg->nr = 0;
	rcu_assign_pointer(uid_hide_cur, cfg);

	if (!proc_create("uid_hide", 0600, NULL, &uid_hide_fops))
		pr_warn("uid_hide: failed to create /proc/uid_hide\n");

	return 0;
}
late_initcall(uid_hide_init);