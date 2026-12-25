# Reedx Beta 0.0.2

中文 | [English](README_en.md)

## 简介
- Reedx是一个由一名中国初中生完全使用C语言编写的类`Unix`宏内核,按照POSIX标准,可以运行基本的Unix程序,当前版本为测试版
- 目前仅支持`x86-64`架构，使用固定的UEFI引导程序启动，内核为ELF文件，主分区仅支持`EXT2`
- 目前支持的硬件驱动有`PS/2键盘驱动`,`ATA(IDE)驱动`,`SATA(AHCI)驱动`,`NVMe驱动`,`Intel VMD驱动`

[源代码仓库](https://github.com/Chunyi1031/Reedx_Kernel)

## 更新内容
### 存储与文件系统
- 重写VFS：superblock、inode 缓存、dcache、挂载树、完整路径解析
- 新增ext2（可读写，含三级间接块）并作为根文件系统；FAT32接入新VFS
- 新增块设备层：块抽象、块缓存、分区扫描
- 新增虚拟文件系统：devtmpfs、procfs、sysfs、ramfs、最小 cgroup2
- 支持挂载命名空间、bind mount、硬链接、符号链接
- 分区/块设备信息更详细，修复写入分区后未更新空闲块计数
- `/proc/mounts` 输出真实设备源、`proc` 类型名与 `ro`/`rw`；新增 `/proc/<pid>/fdinfo`
### 进程与权限
- 完整进程身份
- 通用权限检查
### 进程间通信与事件
- AF_UNIX（流/数据报）与AF_NETLINK socket，支持SCM_RIGHTS/SCM_CREDENTIALS
- poll（LT+ET）、inotify、eventfd / timerfd / signalfd / pidfd / memfd
- 统一的poll/select/epoll就绪与唤醒框架
- ptrace:已可直接运行 `strace`（修正 PEEK*/POKE* ABI、GETEVENTMSG、GET_SYSCALL_INFO op/长度与 exec 停止语义，支持读写目标进程缺页/COW/共享文件页）
### 系统调用与内核能力
- 系统调用从94个扩到214个
- 内存管理补齐按需分页、COW、mprotect、mmap/munmap、文件映射回写、惰性用户栈
- ELF 按需加载：文件段按缺页读入，仅预映射栈顶 8 页，BSS/尾部按需给零页，exec 参数缓冲 64KB 分块
- 私有文件映射只读页跨进程共享物理页，写入时再复制；文件页缓存/块缓存上限按物理内存自动放大
- 信号子系统完善（含 EINTR 语义）
- 新增 CPU 探测模块，`/proc/cpuinfo` 输出型号名、缓存、核心数、特性 flags、地址位宽等
- `/proc/<pid>/status` 增加线程数、信号忽略/捕获集；新增 `/sys/class/tty/tty0/active`
- 统计进程及子进程用户态/内核态 CPU 时间
- 调度唤醒改为插入就绪队列头部
- 修复 syscall 审计发现的 39 项行为缺陷；修复 Ctrl+Z 导致 bash 卡死、关机卡死、任务链表竞态、共享 fd 表引用、wait4/waitid 丢失唤醒与等待节点空指针崩溃
### 驱动与终端
- 字符设备注册表
- 终端支持完整ANSI（颜色/光标/滚动区等）、termios行规程、DSR 应答
- 终端输出改为异步缓冲，提升写入速度
- NVMe/AHCI超时恢复、ACPI _S5关机
### 构建
- 内核改为 `-O2` 编译，禁用 SSE/SSE2/MMX/x87/AVX 等指令，增加 `-std=gnu99`、`-fno-strict-aliasing` 等选项，工具链前缀可用 `CROSS_COMPILE` 覆盖

## API接口

### 系统调用 (Syscall)

**调用约定**：用户态通过 `syscall` 指令进入内核（x86_64）。

| 寄存器 | 用途 |
|--------|------|
| `rax` | 系统调用号（返回时存放返回值） |
| `rdi` | 参数 1 |
| `rsi` | 参数 2 |
| `rdx` | 参数 3 |
| `r10` | 参数 4 |
| `r8`  | 参数 5 |
| `r9`  | 参数 6 |

- **返回值**：成功为非负值；失败为 `-errno`（例如 `-ENOENT`、`-EINVAL`）
- **被破坏寄存器**：`rcx`、`r11`（`syscall` 指令的硬件行为，其余寄存器由内核原样保留）

共注册214个系统调用号，下表按功能分组；桩实现/空实现在说明中标注。

#### 文件与 I/O

| 号 | 名称 | 说明 |
|----|------|------|
| 0   | `read` | 从文件描述符读取 |
| 1   | `write` | 向文件描述符写入 |
| 2   | `open` | 打开/创建文件 |
| 3   | `close` | 关闭文件描述符 |
| 4   | `stat` | 按路径获取文件状态 |
| 5   | `fstat` | 按 fd 获取文件状态 |
| 6   | `lstat` | 不跟随末段符号链接的 stat |
| 8   | `lseek` | 移动文件读写偏移 |
| 16  | `ioctl` | 设备控制（终端 termios / 窗口尺寸 / 块设备） |
| 17  | `pread64` | 指定偏移读取（不改变文件指针） |
| 18  | `pwrite64` | 指定偏移写入（不改变文件指针） |
| 19  | `readv` | 分散读取到多个缓冲区 |
| 20  | `writev` | 从多个缓冲区聚集写入 |
| 21  | `access` | 检查文件可访问性 |
| 22  | `pipe` | 创建管道 |
| 32  | `dup` | 复制文件描述符 |
| 33  | `dup2` | 复制到指定 fd 号 |
| 40  | `sendfile` | 文件到文件发送（桩：`EOPNOTSUPP`） |
| 72  | `fcntl` | 文件描述符控制（复制 / 文件锁 / 管道大小） |
| 73  | `flock` | 文件锁（桩实现，恒成功） |
| 74  | `fsync` | 同步文件到存储 |
| 75  | `fdatasync` | 同步文件数据到存储 |
| 76  | `truncate` | 按路径截断/扩展文件 |
| 77  | `ftruncate` | 按 fd 截断/扩展文件 |
| 79  | `getcwd` | 获取当前工作目录 |
| 80  | `chdir` | 切换当前工作目录 |
| 81  | `fchdir` | 按 fd 切换工作目录 |
| 82  | `rename` | 重命名/移动文件 |
| 83  | `mkdir` | 创建目录 |
| 84  | `rmdir` | 删除空目录 |
| 86  | `link` | 硬链接 |
| 87  | `unlink` | 删除文件目录项 |
| 88  | `symlink` | 创建符号链接 |
| 89  | `readlink` | 读取符号链接目标 |
| 90  | `chmod` | 修改文件权限 |
| 91  | `fchmod` | 按 fd 修改文件权限 |
| 92  | `chown` | 按路径修改属主/属组 |
| 93  | `fchown` | 按 fd 修改属主/属组 |
| 94  | `lchown` | 不跟随符号链接的 chown |
| 95  | `umask` | 设置权限掩码 |
| 133 | `mknod` | 创建设备/特殊节点 |
| 161 | `chroot` | 改变进程根目录 |
| 217 | `getdents64` | 读取目录项 |
| 221 | `fadvise64` | 文件访问建议（空实现） |
| 257 | `openat` | 相对 dirfd 打开 |
| 258 | `mkdirat` | 相对 dirfd 创建目录 |
| 259 | `mknodat` | 相对 dirfd 创建设备节点 |
| 260 | `fchownat` | 相对 dirfd 修改属主/属组 |
| 262 | `newfstatat` | 相对 dirfd 获取状态 |
| 263 | `unlinkat` | 相对 dirfd 删除目录项 |
| 264 | `renameat` | 相对 dirfd 重命名 |
| 265 | `linkat` | 相对 dirfd 硬链接 |
| 266 | `symlinkat` | 相对 dirfd 创建符号链接 |
| 267 | `readlinkat` | 相对 dirfd 读取链接 |
| 268 | `fchmodat` | 相对 dirfd 修改权限 |
| 269 | `faccessat` | 相对 dirfd 检查权限 |
| 275 | `splice` | 管道搬运（桩：`EOPNOTSUPP`） |
| 276 | `tee` | 管道复制（桩：`EOPNOTSUPP`） |
| 277 | `sync_file_range` | 同步文件区间（空实现） |
| 278 | `vmsplice` | 用户页→管道（桩：`EOPNOTSUPP`） |
| 280 | `utimensat` | 设置文件时间戳 |
| 285 | `fallocate` | 预分配文件空间 |
| 292 | `dup3` | 复制 fd（带 flags） |
| 293 | `pipe2` | 创建管道（带 flags） |
| 303 | `name_to_handle_at` | 文件句柄查询（桩：`EOPNOTSUPP`） |
| 316 | `renameat2` | 带标志的重命名 |
| 326 | `copy_file_range` | 文件区间复制（桩：`EOPNOTSUPP`） |
| 332 | `statx` | 扩展文件状态查询 |
| 436 | `close_range` | 批量关闭 fd |
| 437 | `openat2` | 带 resolve 标志的 openat |
| 439 | `faccessat2` | faccessat 变体 |
| 452 | `fchmodat2` | fchmodat 变体 |

#### 文件系统与挂载

| 号 | 名称 | 说明 |
|----|------|------|
| 137 | `statfs` | 查询文件系统信息 |
| 138 | `fstatfs` | 按 fd 查询文件系统信息 |
| 153 | `vhangup` | 挂断当前终端 |
| 162 | `sync` | 全盘同步 |
| 165 | `mount` | 挂载文件系统 / bind mount |
| 166 | `umount2` | 卸载文件系统 |
| 442 | `mount_setattr` | 修改挂载属性（no-op） |

#### 内存管理

| 号 | 名称 | 说明 |
|----|------|------|
| 9   | `mmap` | 建立内存映射（匿名/文件，`MAP_PRIVATE`/`MAP_SHARED`） |
| 10  | `mprotect` | 修改内存保护属性 |
| 11  | `munmap` | 解除内存映射 |
| 12  | `brk` | 调整堆顶（program break） |
| 26  | `msync` | 回写映射到文件 |
| 27  | `mincore` | 查询页面是否在内存中 |
| 28  | `madvise` | 内存访问建议（空实现） |
| 324 | `membarrier` | 内存屏障（空实现） |

#### 进程与线程

| 号 | 名称 | 说明 |
|----|------|------|
| 39  | `getpid` | 获取进程 ID |
| 56  | `clone` | 创建任务（线程/进程，带 flags） |
| 57  | `fork` | 复制进程（写时复制） |
| 58  | `vfork` | 复制进程（父进程阻塞） |
| 59  | `execve` | 加载并执行新程序（ELF，含 `PT_INTERP`） |
| 60  | `exit` | 退出当前线程 |
| 61  | `wait4` | 等待子进程并回收 |
| 101 | `ptrace` | 进程跟踪 |
| 109 | `setpgid` | 设置进程组 |
| 110 | `getppid` | 获取父进程 ID |
| 111 | `getpgrp` | 获取进程组 ID |
| 112 | `setsid` | 新建会话并成为会话首进程 |
| 121 | `getpgid` | 获取指定进程的进程组 ID |
| 124 | `getsid` | 获取会话 ID |
| 157 | `prctl` | 进程控制 |
| 158 | `arch_prctl` | 架构相关（`ARCH_SET_FS`/`ARCH_GET_FS`） |
| 186 | `gettid` | 获取线程 ID |
| 218 | `set_tid_address` | 设置 clear_child_tid |
| 231 | `exit_group` | 退出整个线程组 |
| 247 | `waitid` | 等待子进程状态 |
| 272 | `unshare` | 解除共享命名空间/资源 |
| 273 | `set_robust_list` | 设置 robust futex 链表 |
| 308 | `setns` | 加入已有命名空间 |
| 322 | `execveat` | 相对 dirfd 执行程序 |

#### 信号

| 号 | 名称 | 说明 |
|----|------|------|
| 13  | `rt_sigaction` | 设置信号处理动作 |
| 14  | `rt_sigprocmask` | 设置信号掩码 |
| 15  | `rt_sigreturn` | 从信号处理函数返回 |
| 34  | `pause` | 挂起直到收到信号 |
| 37  | `alarm` | 设置秒级定时闹钟 |
| 62  | `kill` | 发送信号 |
| 128 | `rt_sigtimedwait` | 等待指定信号 |
| 131 | `sigaltstack` | 设置备用信号栈 |
| 200 | `tkill` | 向单个线程发送信号 |
| 234 | `tgkill` | 向线程组内的指定线程发送信号 |
| 297 | `rt_tgsigqueueinfo` | 带数据的线程定向信号（复用 `tgkill`） |

#### 进程间通信与事件

| 号 | 名称 | 说明 |
|----|------|------|
| 7   | `poll` | 等待 fd 上的事件 |
| 23  | `select` | I/O 多路复用（等待 fd 可读/可写/异常） |
| 41  | `socket` | 创建 `AF_UNIX`/`AF_NETLINK` 套接字 |
| 42  | `connect` | 连接套接字 |
| 43  | `accept` | 接受连接 |
| 44  | `sendto` | 发送数据（可带目标地址） |
| 45  | `recvfrom` | 接收数据（可取源地址） |
| 46  | `sendmsg` | 发送消息（iov + 控制消息） |
| 47  | `recvmsg` | 接收消息（iov + 控制消息） |
| 48  | `shutdown` | 关闭套接字方向 |
| 49  | `bind` | 绑定地址 |
| 50  | `listen` | 监听连接 |
| 51  | `getsockname` | 取本端地址 |
| 52  | `getpeername` | 取对端地址 |
| 53  | `socketpair` | 创建已连接的套接字对 |
| 54  | `setsockopt` | 设置套接字选项 |
| 55  | `getsockopt` | 获取套接字选项 |
| 202 | `futex` | 快速用户态互斥（`FUTEX_WAIT`/`FUTEX_WAKE`） |
| 232 | `epoll_wait` | 等待 epoll 事件 |
| 233 | `epoll_ctl` | 增删改 epoll 关注项 |
| 254 | `inotify_add_watch` | 添加 inotify 监视 |
| 255 | `inotify_rm_watch` | 删除 inotify 监视 |
| 270 | `pselect6` | I/O 多路复用（带信号掩码） |
| 271 | `ppoll` | 等待 fd 事件（带信号掩码，纳秒超时） |
| 281 | `epoll_pwait` | 带信号掩码的 epoll_wait |
| 283 | `timerfd_create` | 创建定时器 fd |
| 286 | `timerfd_settime` | 设置定时器 fd 时间 |
| 287 | `timerfd_gettime` | 获取定时器 fd 时间 |
| 288 | `accept4` | 接受连接（带 flags） |
| 289 | `signalfd4` | 创建信号 fd |
| 290 | `eventfd2` | 创建事件计数 fd |
| 291 | `epoll_create1` | 创建 epoll 实例 |
| 294 | `inotify_init1` | 创建 inotify 实例 |
| 319 | `memfd_create` | 创建匿名内存文件 |
| 424 | `pidfd_send_signal` | 通过 pidfd 发送信号 |
| 434 | `pidfd_open` | 打开进程得到 pidfd |
| 441 | `epoll_pwait2` | 带纳秒超时的 epoll_pwait |

#### 时间

| 号 | 名称 | 说明 |
|----|------|------|
| 35  | `nanosleep` | 高精度睡眠 |
| 96  | `gettimeofday` | 获取墙上时间（秒 + 微秒） |
| 164 | `settimeofday` | 设置墙上时间 |
| 201 | `time` | 获取秒级时间 |
| 228 | `clock_gettime` | 获取指定时钟时间 |
| 229 | `clock_getres` | 获取时钟精度 |
| 230 | `clock_nanosleep` | 定时睡眠 |

#### 用户与权限

| 号 | 名称 | 说明 |
|----|------|------|
| 102 | `getuid` | 获取真实用户 ID |
| 104 | `getgid` | 获取真实组 ID |
| 105 | `setuid` | 设置用户 ID |
| 106 | `setgid` | 设置组 ID |
| 107 | `geteuid` | 获取有效用户 ID |
| 108 | `getegid` | 获取有效组 ID |
| 113 | `setreuid` | 设置真实/有效用户 ID |
| 114 | `setregid` | 设置真实/有效组 ID |
| 115 | `getgroups` | 获取附加组列表 |
| 116 | `setgroups` | 设置附加组列表 |
| 117 | `setresuid` | 设置真实/有效/保存的用户 ID |
| 118 | `getresuid` | 获取真实/有效/保存的用户 ID |
| 119 | `setresgid` | 设置真实/有效/保存的组 ID |
| 120 | `getresgid` | 获取真实/有效/保存的组 ID |
| 122 | `setfsuid` | 设置文件系统用户 ID |
| 123 | `setfsgid` | 设置文件系统组 ID |
| 125 | `capget` | 获取能力集 |
| 126 | `capset` | 设置能力集 |

#### 资源与调度

| 号 | 名称 | 说明 |
|----|------|------|
| 97  | `getrlimit` | 获取资源限制 |
| 98  | `getrusage` | 获取进程/子进程资源用量（CPU 时间） |
| 100 | `times` | 获取进程时间统计（tms） |
| 140 | `getpriority` | 获取进程优先级 |
| 141 | `setpriority` | 设置进程优先级 |
| 146 | `sched_get_priority_max` | 调度策略优先级上限 |
| 147 | `sched_get_priority_min` | 调度策略优先级下限 |
| 160 | `setrlimit` | 设置资源限制 |
| 204 | `sched_getaffinity` | 获取 CPU 亲和性掩码 |
| 302 | `prlimit64` | 获取/设置资源限制 |

#### 系统信息与管理

| 号 | 名称 | 说明 |
|----|------|------|
| 63  | `uname` | 获取系统信息 |
| 99  | `sysinfo` | 获取内存/进程统计 |
| 103 | `syslog` | 读取内核日志（`/dev/kmsg` 同一数据源） |
| 135 | `personality` | 查询/设置执行域 |
| 169 | `reboot` | 重启 / 关机 / 停机 |
| 170 | `sethostname` | 设置主机名 |
| 171 | `setdomainname` | 设置域名 |
| 318 | `getrandom` | 获取随机字节 |
| 321 | `bpf` | 桩：`EOPNOTSUPP` |

#### 扩展属性

| 号 | 名称 | 说明 |
|----|------|------|
| 188 | `setxattr` | 设置扩展属性（桩：`EOPNOTSUPP`） |
| 190 | `fsetxattr` | 按 fd 设置扩展属性（桩：`EOPNOTSUPP`） |
| 191 | `getxattr` | 读取扩展属性（返回 `ENODATA`） |
| 192 | `lgetxattr` | 不跟随符号链接读取（`ENODATA`） |
| 193 | `fgetxattr` | 按 fd 读取（`ENODATA`） |
| 194 | `listxattr` | 列出扩展属性名（返回空） |
| 195 | `llistxattr` | 不跟随符号链接列出（空） |
| 196 | `flistxattr` | 按 fd 列出（空） |
| 197 | `removexattr` | 删除扩展属性（桩：`EOPNOTSUPP`） |
| 198 | `lremovexattr` | 不跟随符号链接删除（`EOPNOTSUPP`） |
| 199 | `fremovexattr` | 按 fd 删除（`EOPNOTSUPP`） |

#### 常用常量

| 类别 | 常量 |
|------|------|
| `open` 标志 | `O_RDONLY` `O_WRONLY` `O_RDWR` `O_CREAT` `O_EXCL` `O_TRUNC` `O_APPEND` `O_NONBLOCK` `O_DIRECTORY` `O_CLOEXEC` |
| `mmap` 保护 | `PROT_NONE` `PROT_READ` `PROT_WRITE` `PROT_EXEC` |
| `mmap` 标志 | `MAP_SHARED` `MAP_PRIVATE` `MAP_FIXED` `MAP_ANONYMOUS` |
| `lseek` | `SEEK_SET` `SEEK_CUR` `SEEK_END` |
| `*at` 系列 | `AT_FDCWD` `AT_EMPTY_PATH` `AT_SYMLINK_NOFOLLOW` `AT_REMOVEDIR` |
| 时间戳 | `UTIME_NOW` `UTIME_OMIT` |
| `fcntl` | `F_DUPFD` `F_GETFD` `F_SETFD` `F_GETFL` `F_SETFL` `F_GETLK` `F_SETLK` `F_SETLKW` `F_DUPFD_CLOEXEC` `F_SETPIPE_SZ` `F_GETPIPE_SZ` |
| `futex` 操作 | `FUTEX_WAIT` `FUTEX_WAKE` `FUTEX_REQUEUE` `FUTEX_CMP_REQUEUE` `FUTEX_WAIT_BITSET` `FUTEX_WAKE_BITSET` |
| `clockid` | `CLOCK_REALTIME` `CLOCK_MONOTONIC` `CLOCK_PROCESS_CPUTIME_ID` `CLOCK_REALTIME_COARSE` `CLOCK_MONOTONIC_COARSE` |
| `wait` 选项 | `WNOHANG` |
| `poll` 事件 | `POLLIN` `POLLPRI` `POLLOUT` `POLLERR` `POLLHUP` `POLLNVAL` |
| `epoll` | `EPOLLIN` `EPOLLOUT` `EPOLLERR` `EPOLLHUP` `EPOLLET` `EPOLL_CTL_ADD` `EPOLL_CTL_DEL` `EPOLL_CTL_MOD` |
| `socket` 域/类型 | `AF_UNIX` `AF_NETLINK` `SOCK_STREAM` `SOCK_DGRAM` `SOCK_NONBLOCK` `SOCK_CLOEXEC` |
| `socket` 消息标志 | `MSG_PEEK` `MSG_DONTWAIT` `MSG_TRUNC` `MSG_CTRUNC` |
| `socket` 选项 | `SOL_SOCKET` `SO_TYPE` `SO_ERROR` `SO_SNDBUF` `SO_RCVBUF` `SO_PASSCRED` `SO_PEERCRED` `SO_SNDTIMEO` `SO_RCVTIMEO` `SO_ACCEPTCONN` |
| `SCM` 控制消息 | `SCM_RIGHTS` `SCM_CREDENTIALS` |
| 信号 | `SIGHUP` `SIGINT` `SIGQUIT` `SIGILL` `SIGTRAP` `SIGABRT` `SIGBUS` `SIGFPE` `SIGKILL` `SIGUSR1` `SIGSEGV` `SIGUSR2` `SIGPIPE` `SIGALRM` `SIGTERM` `SIGCHLD` `SIGCONT` `SIGSTOP` `SIGTSTP` `SIGTTIN` `SIGTTOU` `SIGURG` `SIGWINCH` |
| `inotify` 事件 | `IN_ACCESS` `IN_MODIFY` `IN_ATTRIB` `IN_CLOSE_WRITE` `IN_CLOSE_NOWRITE` `IN_OPEN` `IN_MOVED_FROM` `IN_MOVED_TO` `IN_CREATE` `IN_DELETE` `IN_DELETE_SELF` `IN_MOVE_SELF` `IN_Q_OVERFLOW` `IN_IGNORED` `IN_ISDIR` `IN_ONLYDIR` `IN_ONESHOT` `IN_ALL_EVENTS` |
| `errno` | `EPERM` `ENOENT` `ESRCH` `EINTR` `EIO` `EBADF` `ECHILD` `EAGAIN` `ENOMEM` `EACCES` `EFAULT` `EEXIST` `ENODEV` `ENOTDIR` `EISDIR` `EINVAL` `ENFILE` `ENOSPC` `EPIPE` `ERANGE` `ENOSYS` `ENOTEMPTY` `EOPNOTSUPP` `ETIMEDOUT` |

### 内核启动参数
```c
typedef struct {
  UINT32                  Type;
  EFI_PHYSICAL_ADDRESS    PhysicalStart;
  EFI_VIRTUAL_ADDRESS     VirtualStart;
  UINT64                  NumberOfPages;
  UINT64                  Attribute;
} EFI_MEMORY_DESCRIPTOR;

typedef struct memory_info {
    UINT64 MapSize;
    UINT64 DescriptorSize;
    UINT32 DescriptorVersion;
    EFI_MEMORY_DESCRIPTOR *Buffer;
} __attribute__((packed)) memory_info_t;

typedef struct screen_info {
    _Bool       IsAvailable;
    UINT32*     FrameBuffer;
    UINTN       FrameBuffer_Size;
    UINT32      Hieght;
    UINT32      Width;
    EFI_GRAPHICS_PIXEL_FORMAT PixelFormat;
}__attribute__((packed)) screen_info_t;

typedef struct disk_info {
    _Bool IsGpt;
    EFI_GUID PartitionGuid;
    EFI_DEVICE_PATH_PROTOCOL *DevicePath;
}__attribute__((packed)) disk_info_t;

typedef struct boot_param {
    memory_info_t MemoryInfo;//内存信息
    screen_info_t ScreenInfo;//屏幕信息
    disk_info_t DiskInfo;//磁盘信息
    VOID* RSDP;//RSDP地址
    SMBIOS_TABLE_ENTRY_POINT *SMBIOS;//SMBIOS节点地址
    EFI_RUNTIME_SERVICES *RuntimeServices;//运行时服务
    UINTN RandomSeed;//随机数种子
    UINTN KernelAddress;//内核地址
    UINTN KernelSize;//内核大小
    UINTN KernelStackAddress;//内核栈地址
    UINTN KernelStackSize;//内核栈大小
    _Bool PrintLog;//是否显示日志到屏幕
}__attribute__((packed)) boot_param_t;
```

## 编译，安装及运行
- 此系统所有组件必须安装在ESP分区，ESP分区为FAT32格式
- 注意：此内核还在开发阶段，不建议作为主力操作系统的内核

### ESP分区目录结构（使用默认引导程序）
```text
/
├─EFI
| └─BOOT
|   ├─BOOTX64.EFI
|   └─BOOTCFG.TXT
└─SYS
  └─KERNEL.ELF
```
### BOOTCFG.TXT:
```text
QD
```

### `init`加载顺序

1.`/sbin/init`

2.`/bin/init`

### 编译

所需软件包：

- `build-essential`
- `binutils`
- `gcc-x86-64-linux-gnu`

构建命令见`make help`

### 虚拟机测试（可选）

所需软件包：

- `coreutils`
- `parted`
- `util-linux`
- `dosfstools`
- `util-linux`
- `udisks2`
- `qemu-system-x86_64`
- Linux内核`kvm`模块
- `OVMF.fd`固件，需放在源代码根目录

## 参与开发:
- Liu Chunyi(65%)：主导开发
- DeepSeek V4(35%)：辅助开发
- 感谢所有为内核开发做出贡献的人

## [开源许可证](LICENSE)