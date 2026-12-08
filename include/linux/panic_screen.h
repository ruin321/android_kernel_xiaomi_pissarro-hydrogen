#ifndef _LINUX_PANIC_SCREEN_H
#define _LINUX_PANIC_SCREEN_H

#ifdef CONFIG_PANIC_SCREEN
void panic_screen_capture(const char *s, int len);
void panic_screen_show(const char *title);
#else
static inline void panic_screen_capture(const char *s, int len) { }
static inline void panic_screen_show(const char *title) { }
#endif

#endif /* _LINUX_PANIC_SCREEN_H */
