# Hydrogen UID Hide v2

内核 `/proc/uid_hide` 的配置模块。内核负责「不让你看见」，模块负责「谁不看见谁」这份名单从哪来、什么时候生效。

## 它解决什么

包被 HMA / SUSFS 隐藏后进程还活着，检测器就绕开包名直接枚举 `/proc`，按 uid 找「有进程却没包」的组合。内核侧在 `proc_pid_readdir()` 和 `proc_pid_lookup()` 两处把目标 uid 直接抹掉，检测器无论按目录扫还是按 pid 猜，都拿不到东西。

模块把这份「抹掉谁」的名单做成可配置的：既可以全局隐藏，也可以只对某个 app 隐藏，还能给某个 app 开豁免。

## 要求

- 内核带 uid_hide **v2**（`/proc/uid_hide` 存在，且 `cat /proc/uid_hide` 输出里有 `enabled` / `default` / `hide` / `show` 四行）
- KernelSU / Magisk 任一

## 用法

配置文件：`/data/adb/modules/hydrogen_uidhide/config.conf`

```sh
# 所有 app 都看不到
default com.termux
default me.weishu.kernelsu

# 只让春秋看不到 termux
hide com.chunqiunativecheck com.termux

# 这个 app 谁都能看见（豁免 default）
show com.safebox.desk
```

改完下发：

```sh
su -c 'sh /data/adb/modules/hydrogen_uidhide/uidhide apply'
```

命令行快捷操作：

```sh
sh /data/adb/modules/hydrogen_uidhide/uidhide show      # 看内核里现在的规则
sh /data/adb/modules/hydrogen_uidhide/uidhide list      # 只看解析结果，不写内核
sh /data/adb/modules/hydrogen_uidhide/uidhide add com.termux
sh /data/adb/modules/hydrogen_uidhide/uidhide hide com.chunqiunativecheck com.termux
sh /data/adb/modules/hydrogen_uidhide/uidhide showapp com.safebox.desk
sh /data/adb/modules/hydrogen_uidhide/uidhide rm com.termux
sh /data/adb/modules/hydrogen_uidhide/uidhide off       # 总开关（规则保留）
```

开机由 `service.sh` 自动 `apply`，不用每次手动。

## 内核侧语义

| 规则 | 含义 | 判定优先级 |
|---|---|---|
| `hide <caller> <target>` | 只有 caller 看不到 target | 1（最高） |
| `show <caller>` | caller 谁都能看见 | 2 |
| `default <target>` | 所有 app 都看不到 target | 3 |

另外，`euid < 10000` 的调用者（root / shell / system_server / zygote）永不干预；调用者看自己永远放行，app 内部的 `ps` 不受影响。

## 边界

- 只影响 `/proc` 的目录枚举和 `<pid>` 查找，不影响功能、不影响 binder、不影响 app 自己的文件。
- 规则上限 256 条，单次配置写入上限 4096 字节。
- 内核 v1（增量 `+uid` 接口）与本模块不兼容，`apply` 会报写入失败。