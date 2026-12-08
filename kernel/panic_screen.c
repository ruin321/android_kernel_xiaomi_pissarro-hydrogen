/*
 * kernel/panic_screen.c
 *
 * 在 panic / oops 时，把内核日志直接画到 framebuffer 上，
 * 复刻经典 Linux "Kernel panic - not syncing: ..." 白字黑底画面。
 *
 * 设计原则：
 *  - 平时完全不接管显示（不碰 VT / fbcon），Android 显示链路不受影响；
 *  - 只在 oops/panic 时抓取 printk 文本，panic 末尾一次性刷到 fb0；
 *  - 提供 /proc/panic_screen 作为运行时自检入口（写 1 即画一屏），
 *    用于验证这块 fb 到底还在不在 scanout。
 */

#include <linux/kernel.h>
#include <linux/irqflags.h>
#include <linux/delay.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/fb.h>
#include <linux/font.h>
#include <linux/fs.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/panic_screen.h>

#if IS_ENABLED(CONFIG_DRM_FBDEV_EMULATION)
/* 由 drivers/gpu/drm/drm_fb_helper.c 导出：把 fbdev 抢回 CRTC 扫描输出 */
struct drm_fb_helper;
extern int drm_fb_helper_panic_restore(struct drm_fb_helper *fb_helper);
extern void drm_fb_helper_cfb_imageblit(struct fb_info *info,
					const struct fb_image *image);
#endif

#define PS_LOG_SIZE	4096
#define PS_LINE_MAX	160

static char ps_log[PS_LOG_SIZE];
static size_t ps_log_len;

static const struct font_desc *ps_font = &font_vga_8x16;

/*
 * 抓取 printk 文本：只在 oops_in_progress 非 0 时生效，
 * 也就是 panic() 里 bust_spinlocks(1) 之后的所有输出
 * （"Kernel panic - not syncing: ..." 以及 dump_stack() 的调用栈）。
 */
void panic_screen_capture(const char *s, int len)
{
	unsigned long flags;

	if (!oops_in_progress || !s || len <= 0)
		return;
	if (len > PS_LINE_MAX)
		len = PS_LINE_MAX;

	local_irq_save(flags);
	if (ps_log_len + len >= PS_LOG_SIZE) {
		/* 满了就丢掉前半段，保留最近的输出 */
		size_t keep = PS_LOG_SIZE / 2;
		memmove(ps_log, ps_log + (ps_log_len > keep ? ps_log_len - keep : 0),
			ps_log_len > keep ? keep : ps_log_len);
		ps_log_len = ps_log_len > keep ? keep : ps_log_len;
	}
	memcpy(ps_log + ps_log_len, s, len);
	ps_log_len += len;
	ps_log[ps_log_len] = '\0';
	local_irq_restore(flags);
}
EXPORT_SYMBOL(panic_screen_capture);

static struct fb_info *ps_get_fb(void)
{
	int i;

	for (i = 0; i < FB_MAX; i++) {
		if (registered_fb[i])
			return registered_fb[i];
	}
	return NULL;
}

static int ps_colors(struct fb_info *info, u32 *fg, u32 *bg)
{
	switch (info->var.bits_per_pixel) {
	case 16:
		*fg = 0xffff;
		*bg = 0x0000;
		return 0;
	case 24:
	case 32:
		*fg = 0x00ffffff;
		*bg = 0x000000;
		return 0;
	default:
		return -EINVAL;
	}
}

static void ps_draw_char(struct fb_info *info, int x, int y,
			 unsigned char c, u32 fg, u32 bg)
{
	struct fb_image img;
	const unsigned char *glyph;

	if (!ps_font || !ps_font->data)
		return;
	glyph = (const unsigned char *)ps_font->data + (unsigned int)c * 16;

	memset(&img, 0, sizeof(img));
	img.dx = x;
	img.dy = y;
	img.width = 8;
	img.height = 16;
	img.depth = 1;
	img.fg_color = fg;
	img.bg_color = bg;
	img.data = (const char *)glyph;

	info->fbops->fb_imageblit(info, &img);
}

static void ps_paint(struct fb_info *info, const char *title)
{
	struct fb_fillrect rect;
	u32 fg, bg;
	unsigned int cols, rows;
	const char *p;
	int line = 0, col = 0;
	char buf[PS_LINE_MAX + 1];
	const char *text = ps_log_len ? ps_log : (title ? title : "");

	if (!info || !info->fbops || !info->fbops->fb_fillrect ||
	    !info->fbops->fb_imageblit || !info->screen_base)
		return;
	if (ps_colors(info, &fg, &bg))
		return;

	cols = info->var.xres / 8;
	rows = info->var.yres / 16;
	if (!cols || !rows)
		return;

	/* 整屏刷黑 */
	memset(&rect, 0, sizeof(rect));
	rect.dx = 0;
	rect.dy = 0;
	rect.width = info->var.xres;
	rect.height = info->var.yres;
	rect.color = bg;
	rect.rop = ROP_COPY;
	info->fbops->fb_fillrect(info, &rect);

	/* 左上角留一点边距，经典 panic 画面没有居中 */
	for (p = text; *p && line < (int)rows; p++) {
		if (*p == '\r')
			continue;
		if (*p == '\n') {
			line++;
			col = 0;
			continue;
		}
		buf[0] = (char)*p;
		ps_draw_char(info, col * 8 + 4, line * 16 + 4, buf[0], fg, bg);
		col++;
		if (col >= (int)cols - 1) {
			line++;
			col = 0;
		}
	}
}

void panic_screen_show(const char *title)
{
	struct fb_info *info;

	info = ps_get_fb();
	if (!info)
		return;

	/*
	 * 注意：这里不做 DRM 接管。实测在 MTK 平台上从任意进程上下文调用
	 * restore_fbdev_mode_atomic() 会在 mtk_atomic_complete() -> mtk_fb_wait()
	 * 里空指针崩溃（display 处于 idle/LP 状态时 fence 等不到）。
	 * 所以只画 fb0：开机早期（SurfaceFlinger 还没接管扫描输出）panic 可见，
	 * Android 起来以后的 panic 只画进显存，屏幕上看不到。
	 */
	/* 尝试拿 fb 锁，拿不到也照画：panic 现场越简单越好 */
	if (mutex_trylock(&info->lock)) {
		ps_paint(info, title);
		mutex_unlock(&info->lock);
	} else {
		ps_paint(info, title);
	}
}
EXPORT_SYMBOL(panic_screen_show);


/* ---- 上次 panic 回放：直接从 ramoops 里抠原文 ---- */

#define PS_REPLAY_MAX	8192
#define PS_REPLAY_LINES	44
#define PS_REPLAY_HOLD	6000	/* 第一屏停留 6 秒，够看清 */

static char ps_replay_buf[PS_REPLAY_MAX];

static int ps_locate_ramoops(phys_addr_t *base, size_t *size)
{
	struct device_node *rm, *np = NULL;
	struct resource res;
	int ret = -ENODEV;

	rm = of_find_node_by_path("/reserved-memory");
	if (!rm)
		return -ENODEV;

	if (of_device_is_compatible(rm, "ramoops")) {
		np = of_node_get(rm);
	} else {
		struct device_node *child;

		for_each_child_of_node(rm, child) {
			if (of_device_is_compatible(child, "ramoops")) {
				np = of_node_get(child);
				of_node_put(child);
				break;
			}
		}
	}
	of_node_put(rm);

	if (np && !of_address_to_resource(np, 0, &res)) {
		*base = res.start;
		*size = resource_size(&res);
		ret = 0;
	}
	of_node_put(np);
	return ret;
}

/*
 * 在 ramoops 里找到上一次的 oops 原文，取 44 行画到第一屏。
 * 这个时机 fb0 还挂在 CRTC 上（SurfaceFlinger 没起来），所以看得见，
 * 而且完全不碰 MTK 的原子提交，没有 #22 那个崩溃风险。
 */
static int ps_replay_ramoops(void)
{
	phys_addr_t base;
	size_t size, i;
	void __iomem *iomap;
	const char *map, *start = NULL;
	int lines = 0;
	size_t out = 0;

	if (ps_locate_ramoops(&base, &size) || size < 4096)
		return 0;

	iomap = ioremap_cache(base, size);
	if (!iomap)
		return 0;
	map = (const char *)iomap;

	/* 优先找 oops 头，找不到就退到 panic 行 */
	for (i = 0; i + 24 < size; i++)
		if (!memcmp(map + i, "Unable to handle", 16))
			start = map + i;
	if (!start)
		for (i = 0; i + 24 < size; i++)
			if (!memcmp(map + i, "Kernel panic - not syncing", 26))
				start = map + i;
	if (!start)
		goto out_unmap;

	/* 回退到该行行首 */
	while (start > map && start[-1] != '\n')
        start--;

	while (start < map + size && lines < PS_REPLAY_LINES) {
		const char *q = start;
		size_t len = 0;
		char c;

		while (q < map + size && *q != '\n' && len < 150) {
			c = *q;
			if (c >= 32 && c < 127)
				ps_replay_buf[out++] = c;
			if (out >= PS_REPLAY_MAX - 2)
				break;
			len++;
			q++;
		}
		ps_replay_buf[out++] = '\n';
		if (out >= PS_REPLAY_MAX - 2)
			break;
		/* 到 end trace 就收工，后面全是 wdt 噪声 */
		if (q > start && !memcmp(start, "---[ end trace", 14))
			break;
		while (q < map + size && *q == '\n')
			q++;
		start = q;
		lines++;
	}
	ps_replay_buf[out] = '\0';

	if (!out)
		goto out_unmap;

	pr_info("panic_screen: replaying last oops from ramoops (%d lines)\n",
		lines);
	panic_screen_show(ps_replay_buf);
	mdelay(PS_REPLAY_HOLD);
	iounmap(iomap);
	return 1;

out_unmap:
	iounmap(iomap);
	return 0;
}


/* ---- /proc/panic_screen 读：把 fb0 当前内容打成 ASCII，不用眼睛也能查有没有字 ---- */

#define PS_ASCII_MAX	9000

static char ps_ascii_buf[PS_ASCII_MAX];

static int ps_make_ascii(struct fb_info *info)
{
	unsigned int cols, rows, x, y, bx, by;
	u32 fg, bg, px, lum;
	size_t out = 0;
	const u8 *base = info->screen_base;

	if (ps_colors(info, &fg, &bg))
		return -EINVAL;

	cols = info->var.xres / 8;
	rows = info->var.yres / 16;
	if (cols > 160)
		cols = 160;
	if (rows > 44)
		rows = 44;

	for (y = 0; y < rows && out < PS_ASCII_MAX - 200; y++) {
		for (x = 0; x < cols; x++) {
			u32 sum = 0, n = 0;

			for (by = 0; by < 16; by += 4) {
				const u32 *line = (const u32 *)(base +
					info->fix.line_length * (y * 16 + by));
				for (bx = 0; bx < 8; bx += 2) {
					px = line[x * 8 + bx];
					lum = ((px >> 16) & 0xff) +
					      ((px >> 8) & 0xff) +
					      (px & 0xff);
					sum += lum;
					n++;
				}
			}
			ps_ascii_buf[out++] = (sum / n > 64) ? '#' : '.';
		}
		ps_ascii_buf[out++] = '\n';
	}
	ps_ascii_buf[out] = '\0';
	return out;
}

/* ---- /proc/panic_screen 自检入口 ---- */

static ssize_t ps_proc_write(struct file *file, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	char tmp[8];
	int len;

	if (count > sizeof(tmp) - 1)
		count = sizeof(tmp) - 1;
	if (copy_from_user(tmp, ubuf, count))
		return -EFAULT;
	tmp[count] = '\0';
	len = simple_strtol(tmp, NULL, 10);
	if (len)
		panic_screen_show("panic screen self-test");
	return count;
}

static ssize_t ps_proc_read(struct file *file, char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	struct fb_info *info;
	int len;

	if (*ppos)
		return 0;

	info = ps_get_fb();
	if (!info)
		return -ENODEV;

	len = ps_make_ascii(info);
	if (len <= 0)
		return -EIO;
	if (len > (int)count)
		len = count;
	if (copy_to_user(ubuf, ps_ascii_buf, len))
		return -EFAULT;
	*ppos += len;
	return len;
}

static const struct file_operations ps_fops = {
	.owner = THIS_MODULE,
	.read = ps_proc_read,
	.write = ps_proc_write,
};

static int __init panic_screen_init(void)
{
	proc_create("panic_screen", 0220, NULL, &ps_fops);
	/* 上次启动 panic 过就把 oops 原文画到第一屏（不碰 DRM，零风险） */
	if (ps_replay_ramoops())
		pr_info("panic_screen: last oops replayed\n");
	else {
		/* 没有可回放的记录时也画一屏，验证 fb0 在开机阶段是否在扫描输出 */
		panic_screen_show("boot test: fb0 is scanout");
		mdelay(3000);
	}
	pr_info("panic_screen: ready (fb0=%p, log=%d)\n",
		ps_get_fb(), PS_LOG_SIZE);
	return 0;
}
late_initcall(panic_screen_init);
