// SPDX-License-Identifier: GPL-2.0-only
/**
 * include/syscalls.h
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 * Reedx系统调用接口
 */
#ifndef _SYSCALLS_H_
#define _SYSCALLS_H_

#include <types.h>

//POSIX/x86_64系统调用号
#define SYS_READ                    0
#define SYS_WRITE                   1
#define SYS_OPEN                    2
#define SYS_CLOSE                   3
#define SYS_STAT                    4
#define SYS_FSTAT                   5
#define SYS_LSTAT                   6
#define SYS_POLL                    7
#define SYS_LSEEK                   8
#define SYS_MMAP                    9
#define SYS_MPROTECT                10
#define SYS_MUNMAP                  11
#define SYS_BRK                     12
#define SYS_RT_SIGACTION            13
#define SYS_RT_SIGPROCMASK          14
#define SYS_RT_SIGRETURN            15
#define SYS_IOCTL                   16
#define SYS_PREAD64                 17
#define SYS_PWRITE64                18
#define SYS_READV                   19
#define SYS_WRITEV                  20
#define SYS_ACCESS                  21
#define SYS_PIPE                    22
#define SYS_SELECT                  23
#define SYS_MSYNC                   26
#define SYS_MINCORE                 27
#define SYS_MADVISE                 28
#define SYS_DUP                     32
#define SYS_DUP2                    33
#define SYS_PAUSE                   34
#define SYS_NANOSLEEP               35
#define SYS_ALARM                   37
#define SYS_GETPID                  39
#define SYS_SENDFILE                40
#define SYS_SOCKET                  41
#define SYS_CONNECT                 42
#define SYS_ACCEPT                  43
#define SYS_SENDTO                  44
#define SYS_RECVFROM                45
#define SYS_SENDMSG                 46
#define SYS_RECVMSG                 47
#define SYS_SHUTDOWN                48
#define SYS_BIND                    49
#define SYS_LISTEN                  50
#define SYS_GETSOCKNAME             51
#define SYS_GETPEERNAME             52
#define SYS_SOCKETPAIR              53
#define SYS_SETSOCKOPT              54
#define SYS_GETSOCKOPT              55
#define SYS_CLONE                   56
#define SYS_FORK                    57
#define SYS_VFORK                   58
#define SYS_EXECVE                  59
#define SYS_EXIT                    60
#define SYS_WAIT4                   61
#define SYS_KILL                    62
#define SYS_UNAME                   63
#define SYS_FCNTL                   72
#define SYS_FLOCK                   73
#define SYS_FSYNC                   74
#define SYS_FDATASYNC               75
#define SYS_TRUNCATE                76
#define SYS_FTRUNCATE               77
#define SYS_GETCWD                  79
#define SYS_CHDIR                   80
#define SYS_FCHDIR                  81
#define SYS_RENAME                  82
#define SYS_MKDIR                   83
#define SYS_RMDIR                   84
#define SYS_LINK                    86
#define SYS_UNLINK                  87
#define SYS_SYMLINK                 88
#define SYS_READLINK                89
#define SYS_CHMOD                   90
#define SYS_FCHMOD                  91
#define SYS_CHOWN                   92
#define SYS_FCHOWN                  93
#define SYS_LCHOWN                  94
#define SYS_UMASK                   95
#define SYS_GETTIMEOFDAY            96
#define SYS_GETRLIMIT               97
#define SYS_GETRUSAGE               98
#define SYS_SYSINFO                 99
#define SYS_TIMES                   100
#define SYS_GETUID                  102
#define SYS_SYSLOG                  103
#define SYS_GETGID                  104
#define SYS_SETUID                  105
#define SYS_SETGID                  106
#define SYS_GETEUID                 107
#define SYS_GETEGID                 108
#define SYS_SETPGID                 109
#define SYS_PTRACE                  101
#define SYS_SETSID                  112
#define SYS_SETREUID                113
#define SYS_SETREGID                114
#define SYS_GETGROUPS               115
#define SYS_SETGROUPS               116
#define SYS_SETRESUID               117
#define SYS_SETRESGID               119
#define SYS_GETPPID                 110
#define SYS_GETPGRP                 111
#define SYS_GETRESUID               118
#define SYS_GETRESGID               120
#define SYS_GETPGID                 121
#define SYS_SETFSUID                122
#define SYS_SETFSGID                123
#define SYS_GETSID                  124
#define SYS_CAPGET                  125
#define SYS_CAPSET                  126
#define SYS_RT_SIGTIMEDWAIT         128
#define SYS_SIGALTSTACK             131
#define SYS_MKNOD                   133
#define SYS_PERSONALITY             135
#define SYS_STATFS                  137
#define SYS_FSTATFS                 138
#define SYS_GETPRIORITY             140
#define SYS_SETPRIORITY             141
#define SYS_SCHED_GET_PRIORITY_MAX  146
#define SYS_SCHED_GET_PRIORITY_MIN  147
#define SYS_VHANGUP                 153
#define SYS_PRCTL                   157
#define SYS_ARCH_PRCTL              158
#define SYS_SETRLIMIT               160
#define SYS_CHROOT                  161
#define SYS_SYNC                    162
#define SYS_SETTIMEOFDAY            164
#define SYS_MOUNT                   165
#define SYS_UMOUNT2                 166
#define SYS_REBOOT                  169
#define SYS_SETHOSTNAME             170
#define SYS_SETDOMAINNAME           171
#define SYS_GETTID                  186
#define SYS_SETXATTR                188
#define SYS_FSETXATTR               190
#define SYS_GETXATTR                191
#define SYS_LGETXATTR               192
#define SYS_FGETXATTR               193
#define SYS_LISTXATTR               194
#define SYS_LLISTXATTR              195
#define SYS_FLISTXATTR              196
#define SYS_REMOVEXATTR             197
#define SYS_LREMOVEXATTR            198
#define SYS_FREMOVEXATTR            199
#define SYS_TKILL                   200
#define SYS_TIME                    201
#define SYS_FUTEX                   202
#define SYS_SCHED_GETAFFINITY       204
#define SYS_GETDENTS64              217
#define SYS_SET_TID_ADDRESS         218
#define SYS_FADVISE64               221
#define SYS_CLOCK_GETTIME           228
#define SYS_CLOCK_GETRES            229
#define SYS_CLOCK_NANOSLEEP         230
#define SYS_EXIT_GROUP              231
#define SYS_EPOLL_WAIT              232
#define SYS_EPOLL_CTL               233
#define SYS_TGKILL                  234
#define SYS_WAITID                  247
#define SYS_INOTIFY_ADD_WATCH       254
#define SYS_INOTIFY_RM_WATCH        255
#define SYS_OPENAT                  257
#define SYS_MKDIRAT                 258
#define SYS_MKNODAT                 259
#define SYS_FCHOWNAT                260
#define SYS_NEWFSTATAT              262
#define SYS_UNLINKAT                263
#define SYS_RENAMEAT                264
#define SYS_LINKAT                  265
#define SYS_SYMLINKAT               266
#define SYS_READLINKAT              267
#define SYS_FCHMODAT                268
#define SYS_FACCESSAT               269
#define SYS_PSELECT6                270
#define SYS_PPOLL                   271
#define SYS_UNSHARE                 272
#define SYS_SET_ROBUST_LIST         273
#define SYS_SPLICE                  275
#define SYS_TEE                     276
#define SYS_SYNC_FILE_RANGE         277
#define SYS_VMSPLICE                278
#define SYS_UTIMENSAT               280
#define SYS_EPOLL_PWAIT             281
#define SYS_TIMERFD_CREATE          283
#define SYS_FALLOCATE               285
#define SYS_TIMERFD_SETTIME         286
#define SYS_TIMERFD_GETTIME         287
#define SYS_ACCEPT4                 288
#define SYS_SIGNALFD4               289
#define SYS_EVENTFD2                290
#define SYS_EPOLL_CREATE1           291
#define SYS_DUP3                    292
#define SYS_PIPE2                   293
#define SYS_INOTIFY_INIT1           294
#define SYS_RT_TGSIGQUEUEINFO       297
#define SYS_PRLIMIT64               302
#define SYS_NAME_TO_HANDLE_AT       303
#define SYS_SETNS                   308
#define SYS_RENAMEAT2               316
#define SYS_GETRANDOM               318
#define SYS_MEMFD_CREATE            319
#define SYS_BPF                     321
#define SYS_EXECVEAT                322
#define SYS_MEMBARRIER              324
#define SYS_COPY_FILE_RANGE         326
#define SYS_STATX                   332
#define SYS_PIDFD_SEND_SIGNAL       424
#define SYS_PIDFD_OPEN              434
#define SYS_CLOSE_RANGE             436
#define SYS_OPENAT2                 437
#define SYS_FACCESSAT2              439
#define SYS_EPOLL_PWAIT2            441
#define SYS_MOUNT_SETATTR           442
#define SYS_FCHMODAT2               452

#define LOCK_SH                     1
#define LOCK_EX                     2
#define LOCK_NB                     4
#define LOCK_UN                     8
#define AT_FDCWD                    (-100)
#define AT_EMPTY_PATH               0x1000  //path 为空字符串时对 dirfd 自身操作(glibc fstat 用它)
#define AT_SYMLINK_NOFOLLOW         0x100   //不跟随符号链接

#define UTIME_NOW          0x3FFFFFFFL
#define UTIME_OMIT         0x3FFFFFFEL

#define AT_REMOVEDIR        0x200
#define AT_SYMLINK_FOLLOW   0x400
#define RENAME_NOREPLACE    1
#define RENAME_EXCHANGE     2
#define RENAME_WHITEOUT     4

#define SYSCALL_TABLE_SIZE  512

//POSIX open标志
#define O_RDONLY    0       //只读打开
#define O_WRONLY    1       //只写打开
#define O_RDWR      2       //读写打开
#define O_ACCMODE   3       //访问模式掩码
#define O_CREAT     0x40    //文件不存在则创建
#define O_EXCL      0x80    //与O_CREAT同用: 已存在则失败
#define O_TRUNC     0x200   //打开时截断文件长度为0
#define O_APPEND    0x400   //每次写入追加到文件末尾
#define O_NONBLOCK  0x800   //非阻塞
#define O_DIRECTORY 0x10000 //要求路径必须是一个目录
#define O_NOFOLLOW  0x20000 //不跟随末段符号链接
#define O_PATH      0x200000//只取路径引用,不做实际打开
#define O_TMPFILE   (0x400000 | O_DIRECTORY)//匿名临时文件
#define O_CLOEXEC   0x80000 //exec时关闭

//fcntl命令
#define F_DUPFD   0
#define F_GETFD   1
#define F_SETFD   2
#define F_GETFL   3
#define F_SETFL   4
#define F_GETLK   5
#define F_SETLK   6
#define F_SETLKW  7
#define F_SETOWN  8
#define F_GETOWN  9
#define F_DUPFD_CLOEXEC 1030
#define F_SETPIPE_SZ    1031
#define F_GETPIPE_SZ    1032
#define F_ADD_SEALS     1033
#define F_GET_SEALS     1034

//锁类型
#define F_RDLCK   0
#define F_WRLCK   1
#define F_UNLCK   2

//lseek whence
#define SEEK_SET    0
#define SEEK_CUR    1
#define SEEK_END    2
#define SEEK_DATA   3
#define SEEK_HOLE   4

//mmap保护位
#define PROT_NONE   0x0
#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define PROT_EXEC   0x4

//mmap标志位
#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

//arch_prctl代码
#define ARCH_SET_FS  0x1002 //设置FS段基址
#define ARCH_GET_FS  0x1003 //读取FS段基址

//信号掩码操作
#define SIG_BLOCK    0
#define SIG_UNBLOCK  1
#define SIG_SETMASK  2

//errno值（POSIX）
#define EPERM               1
#define ENOENT              2
#define ESRCH               3
#define EINTR               4
#define EIO                 5
#define ENXIO               6
#define E2BIG               7
#define ENOEXEC             8
#define EBADF               9
#define ECHILD              10
#define EAGAIN              11
#define ENOMEM              12
#define EACCES              13
#define EFAULT              14
#define EBUSY               16
#define EEXIST              17
#define EXDEV               18
#define ENODEV              19
#define ENOTDIR             20
#define EISDIR              21
#define EINVAL              22
#define ENOTTY              25
#define ESPIPE              29
#define ENFILE              23
#define EMFILE              24
#define ENOSPC              28
#define EROFS               30
#define EPIPE               32
#define ERANGE              34
#define ENAMETOOLONG        36
#define ENOSYS              38
#define ENOTEMPTY           39
#define ELOOP               40
#define ENODATA             61
#define ENOTSOCK            88
#define EDESTADDRREQ        89
#define EMSGSIZE            90
#define ENOPROTOOPT         92
#define EPROTONOSUPPORT     93
#define ESOCKTNOSUPPORT     94
#define EOPNOTSUPP          95
#define EAFNOSUPPORT        97
#define EADDRINUSE          98
#define EADDRNOTAVAIL       99
#define ENOBUFS             105
#define ETIMEDOUT           110
#define ECONNREFUSED        111

#define WNOHANG             1 //waitpid选项
#define WUNTRACED           2
#define WEXITED             4 //waitid:等待子进程退出
#define WNOWAIT             0x01000000 //waitid:只返回信息,不回收僵尸

//waitid的idtype
#define P_ALL               0
#define P_PID               1
#define P_PGID              2
#define P_PIDFD             3

//close_range选项
#define CLOSE_RANGE_UNSHARE     2
#define CLOSE_RANGE_CLOEXEC     4

//siginfo.si_code(子进程状态)
#define CLD_EXITED          1
#define CLD_KILLED          2
#define CLD_DUMPED          3
#define CLD_STOPPED         5
#define CLD_CONTINUED       6

//futex操作
#define FUTEX_WAIT            0
#define FUTEX_WAKE            1
#define FUTEX_REQUEUE         3
#define FUTEX_CMP_REQUEUE     4
#define FUTEX_WAIT_BITSET     9
#define FUTEX_WAKE_BITSET     10
#define FUTEX_PRIVATE_FLAG    128
#define FUTEX_CLOCK_REALTIME  256

//socket(2) 标志
#define SOCK_CLOEXEC          0x80000
#define SOCK_NONBLOCK         0x800

//POSIX timespec
typedef struct timespec {
    long tv_sec;//秒
    long tv_nsec;//纳秒（0 ~ 999999999）
} timespec_t;

//writev用iovec
typedef struct iovec {
    void    *iov_base;
    uint64_t iov_len;
} iovec_t;

//prlimit64用rlimit
typedef struct rlimit64 {
    uint64_t rlim_cur;
    uint64_t rlim_max;
} rlimit64_t;

//资源限制的种类
#define RLIMIT_CPU        0
#define RLIMIT_FSIZE      1
#define RLIMIT_DATA       2
#define RLIMIT_STACK      3
#define RLIMIT_CORE       4
#define RLIMIT_RSS        5
#define RLIMIT_NPROC      6
#define RLIMIT_NOFILE     7
#define RLIMIT_MEMLOCK    8
#define RLIMIT_AS         9
#define RLIMIT_LOCKS      10
#define RLIMIT_SIGPENDING 11
#define RLIMIT_MSGQUEUE   12
#define RLIMIT_NICE       13
#define RLIMIT_RTPRIO     14
#define RLIMIT_RTTIME     15
#define RLIMIT_NLIMITS    16
#define RLIM_INFINITY     (~0ULL)

void RlimitGet(int resource, uint64_t *cur, uint64_t *max);//查询一项资源限制

//gettimeofday用timeval
typedef struct timeval {
    long tv_sec;
    long tv_usec;
} timeval_t;

//clock_gettime时钟ID
#define CLOCK_REALTIME           0
#define CLOCK_MONOTONIC          1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_MONOTONIC_RAW      4
#define CLOCK_REALTIME_COARSE    5
#define CLOCK_MONOTONIC_COARSE   6
#define CLOCK_BOOTTIME           7
#define CLOCK_BOOTTIME_ALARM     8
#define CLOCK_TAI                11

//文件类型/权限位(POSIX)
#define S_IFMT   0170000
#define S_IFSOCK 0140000
#define S_IFLNK  0120000
#define S_IFREG  0100000
#define S_IFBLK  0060000
#define S_IFDIR  0040000
#define S_IFCHR  0020000
#define S_IFIFO  0010000
#define S_ISUID  0004000
#define S_ISGID  0002000
#define S_ISVTX  0001000
#define S_IRWXU  00700
#define S_IRWXG  00070
#define S_IRWXO  00007

typedef struct stat {
    uint64_t st_dev;
    uint64_t st_ino;
    uint64_t st_nlink;
    uint32_t st_mode;
    uint32_t st_uid;
    uint32_t st_gid;
    uint32_t __pad0;
    uint64_t st_rdev;
    int64_t  st_size;
    int64_t  st_blksize;
    int64_t  st_blocks;
    int64_t  st_atime;
    int64_t  st_atime_nsec;
    int64_t  st_mtime;
    int64_t  st_mtime_nsec;
    int64_t  st_ctime;
    int64_t  st_ctime_nsec;
    int64_t  __unused[3];
} stat_t;

//statx时间戳
typedef struct statx_timestamp {
    int64_t  tv_sec;
    uint32_t tv_nsec;
    int32_t  __reserved;
} statx_timestamp_t;

//statx结构体(256字节)
typedef struct statx {
    uint32_t stx_mask;
    uint32_t stx_blksize;
    uint64_t stx_attributes;
    uint32_t stx_nlink;
    uint32_t stx_uid;
    uint32_t stx_gid;
    uint16_t stx_mode;
    uint16_t __spare0;
    uint64_t stx_ino;
    uint64_t stx_size;
    uint64_t stx_blocks;
    uint64_t stx_attributes_mask;
    statx_timestamp_t stx_atime;
    statx_timestamp_t stx_btime;
    statx_timestamp_t stx_ctime;
    statx_timestamp_t stx_mtime;
    uint32_t stx_rdev_major;
    uint32_t stx_rdev_minor;
    uint32_t stx_dev_major;
    uint32_t stx_dev_minor;
    uint64_t stx_mnt_id;
    uint32_t stx_dio_mem_align;
    uint32_t stx_dio_offset_align;
    uint64_t __spare3[12];
} statx_t;

//statx的stx_mask位
#define STATX_TYPE        0x0001
#define STATX_MODE        0x0002
#define STATX_NLINK       0x0004
#define STATX_UID         0x0008
#define STATX_GID         0x0010
#define STATX_ATIME       0x0020
#define STATX_MTIME       0x0040
#define STATX_CTIME       0x0080
#define STATX_INO         0x0100
#define STATX_SIZE        0x0200
#define STATX_BLOCKS      0x0400
#define STATX_BASIC_STATS 0x07FF
#define STATX_BTIME       0x0800
#define STATX_MNT_ID      0x1000

extern void syscall_entry(void);//汇编入口（kernel/asm/syscall.S）

void InitSyscall(void);//初始化SYSCALL机制

/**
 * @brief 内核从用户空间拷贝（返回未拷贝字节数，0 = 成功）
 * @param to   用户目标地址
 * @param from 内核源地址
 * @param n    字节数
 */
uint64_t copy_from_user(void *to, const void *from, uint64_t n);
long strncpy_from_user(char *dst, const void *src, long max);
/**
 * @brief 用户从内核拷贝（返回未拷贝字节数，0 = 成功）
 * @param to   内核目标地址
 * @param from 用户源地址
 * @param n    字节数
 */
uint64_t copy_to_user(void *to, const void *from, uint64_t n);

/**
 * @brief 系统调用分发器（由汇编入口调用）
 * @param num 调用号
 * @param a1/a2/a3 参数 1~3
 * @param a5/a6 参数 5~6(参数4在syscall_arg6全局变量中)
 * @return 系统调用返回值（负数 = -errno）
 */
long syscall_dispatch(long num, long a1, long a2, long a3, long a5, long a6);
extern long syscall_arg6;//参数4(r10)保存区

/**
 * @brief 系统调用wait4处理函数
 * @param pid 子进程PID(<0=任意子进程)
 * @param wstatus 输出退出状态(原始退出码)
 * @param options WNOHANG等选项
 * @return 回收的子进程PID,失败返回-errno
 * @author DeepSeek V4 Pro
 */
long sys_waitpid(long pid, long wstatus, long options, long a4, long a5, long a6);

/**
 * @brief 系统调用execve处理函数:加载并执行新程序
 * @param path 程序路径(用户指针)
 * @param argv 参数指针数组(用户指针,以NULL结尾)
 * @param envp 环境变量指针数组(用户指针,可为NULL)
 * @return 成功不返回,失败返回-errno
 */
long sys_execve(long path, long argv, long envp, long a4, long a5, long a6);
long sys_execveat(long dirfd, long path, long argv, long envp, long flags, long a6);

/**
 * @brief 系统调用
 * @param num 调用号
 * @param arg1/arg2/arg3 参数 1~3
 * @return 系统调用返回值
 */
#define syscall(num, arg1, arg2, arg3) ({ \
    long __ret; \
    __asm__ volatile( \
        "syscall" \
        : "=a" (__ret) \
        : "a" (num), \
          "D" (arg1), \
          "S" (arg2), \
          "d" (arg3) \
        : "rcx", "r11", "memory" \
    ); \
    __ret; \
})


#endif
