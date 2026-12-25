# Reedx Beta 0.0.2

English | [中文](README.md)

## Introduction
- Reedx is a Unix-like monolithic kernel written entirely in C by a Chinese middle school student, following the POSIX standard, capable of running basic Unix programs. The current version is a beta release.
- Currently only supports the `x86-64` architecture, boots via a fixed UEFI bootloader, the kernel is an ELF file, and the main partition only supports `EXT2`.
- Currently supported hardware drivers include: `PS/2 keyboard driver`, `ATA(IDE) driver`, `SATA(AHCI) driver`, `NVMe driver`, `Intel VMD driver`.

[Source Code Repository](https://github.com/Chunyi1031/Reedx_Kernel)

## Changelog
### Storage and File System
- Rewrote VFS: superblock, inode cache, dcache, mount tree, full path resolution
- Added ext2 (read-write, with triple indirect blocks) as the root file system; FAT32 connected to the new VFS
- Added block device layer: block abstraction, block cache, partition scanning
- Added virtual file systems: devtmpfs, procfs, sysfs, ramfs, minimal cgroup2
- Support for mount namespaces, bind mounts, hard links, symbolic links
- More detailed partition/block device info; fixed free block count not updated after writing a partition
- `/proc/mounts` now outputs the real device source, `proc` type name and `ro`/`rw`; added `/proc/<pid>/fdinfo`
### Process and Permissions
- Complete process identity
- Generic permission checking
### Inter-Process Communication and Events
- AF_UNIX (stream/datagram) and AF_NETLINK sockets, supporting SCM_RIGHTS/SCM_CREDENTIALS
- poll (LT+ET), inotify, eventfd / timerfd / signalfd / pidfd / memfd
- Unified poll/select/epoll readiness and wakeup framework
- ptrace; `strace` now runs directly (fixed PEEK*/POKE* ABI, GETEVENTMSG, GET_SYSCALL_INFO op/size and exec stop semantics; can read/write tracee's not-present/COW/shared-file pages)
### System Calls and Kernel Capabilities
- System calls expanded from 94 to 214 (added `getrusage`, `times`)
- Memory management completed with demand paging, COW, mprotect, mmap/munmap, file mapping writeback, lazy user stack
- Demand-paged ELF loading: file segments faulted in on demand, only top 8 stack pages prefaulted, BSS/tails yield zero pages on demand, exec arg buffers allocated in 64KB chunks
- Read-only pages of private file mappings share one physical page across processes, copied on write; file page cache and block cache limits scale with physical memory
- Signal subsystem improved (including EINTR semantics)
- Added CPU probing module; `/proc/cpuinfo` reports model name, cache, core count, feature flags, address widths, etc.
- `/proc/<pid>/status` adds thread count and ignored/caught signal sets; added `/sys/class/tty/tty0/active`
- Track user/kernel CPU time for processes and children
- Scheduler wakeups insert at the head of the ready queue
- Fixed 39 behavioral defects found by syscall audit; fixed bash hang on Ctrl+Z, shutdown hang, task list race, shared fd table reference issues, wait4/waitid lost wakeups and a wait-node NULL dereference
### Drivers and Terminal
- Character device registry
- Terminal supports full ANSI (colors/cursor/scroll regions, etc.), termios line discipline, DSR response
- Terminal output changed to asynchronous buffering, improving write speed
- NVMe/AHCI timeout recovery, ACPI _S5 shutdown
### Build
- Kernel is now built with `-O2`, with SSE/SSE2/MMX/x87/AVX instructions disabled, plus `-std=gnu99`, `-fno-strict-aliasing`, etc.; toolchain prefix can be overridden via `CROSS_COMPILE`

## API Interface

### System Calls (Syscall)

**Calling Convention**: User space enters the kernel via the `syscall` instruction (x86_64).

| Register | Purpose |
|----------|---------|
| `rax` | System call number (return value stored here on return) |
| `rdi` | Argument 1 |
| `rsi` | Argument 2 |
| `rdx` | Argument 3 |
| `r10` | Argument 4 |
| `r8`  | Argument 5 |
| `r9`  | Argument 6 |

- **Return value**: Non-negative on success; `-errno` on failure (e.g., `-ENOENT`, `-EINVAL`)
- **Clobbered registers**: `rcx`, `r11` (hardware behavior of the `syscall` instruction; all other registers are preserved by the kernel as-is)

A total of 214 system call numbers are registered; the table below is grouped by function. Stub/empty implementations are noted in the description.

#### File and I/O

| No. | Name | Description |
|-----|------|-------------|
| 0   | `read` | Read from a file descriptor |
| 1   | `write` | Write to a file descriptor |
| 2   | `open` | Open/create a file |
| 3   | `close` | Close a file descriptor |
| 4   | `stat` | Get file status by path |
| 5   | `fstat` | Get file status by fd |
| 6   | `lstat` | stat without following the final symbolic link |
| 8   | `lseek` | Move file read/write offset |
| 16  | `ioctl` | Device control (terminal termios / window size / block device) |
| 17  | `pread64` | Read at specified offset (without changing file pointer) |
| 18  | `pwrite64` | Write at specified offset (without changing file pointer) |
| 19  | `readv` | Scattered read into multiple buffers |
| 20  | `writev` | Gather write from multiple buffers |
| 21  | `access` | Check file accessibility |
| 22  | `pipe` | Create a pipe |
| 32  | `dup` | Duplicate a file descriptor |
| 33  | `dup2` | Duplicate to a specified fd number |
| 40  | `sendfile` | File-to-file send (stub: `EOPNOTSUPP`) |
| 72  | `fcntl` | File descriptor control (duplicate / file locks / pipe size) |
| 73  | `flock` | File locks (stub implementation, always succeeds) |
| 74  | `fsync` | Synchronize file to storage |
| 75  | `fdatasync` | Synchronize file data to storage |
| 76  | `truncate` | Truncate/extend file by path |
| 77  | `ftruncate` | Truncate/extend file by fd |
| 79  | `getcwd` | Get current working directory |
| 80  | `chdir` | Change current working directory |
| 81  | `fchdir` | Change working directory by fd |
| 82  | `rename` | Rename/move a file |
| 83  | `mkdir` | Create a directory |
| 84  | `rmdir` | Remove an empty directory |
| 86  | `link` | Hard link |
| 87  | `unlink` | Remove a file directory entry |
| 88  | `symlink` | Create a symbolic link |
| 89  | `readlink` | Read symbolic link target |
| 90  | `chmod` | Change file permissions |
| 91  | `fchmod` | Change file permissions by fd |
| 92  | `chown` | Change owner/group by path |
| 93  | `fchown` | Change owner/group by fd |
| 94  | `lchown` | chown without following symbolic links |
| 95  | `umask` | Set permission mask |
| 133 | `mknod` | Create device/special node |
| 161 | `chroot` | Change process root directory |
| 217 | `getdents64` | Read directory entries |
| 221 | `fadvise64` | File access advice (empty implementation) |
| 257 | `openat` | Open relative to dirfd |
| 258 | `mkdirat` | Create directory relative to dirfd |
| 259 | `mknodat` | Create device node relative to dirfd |
| 260 | `fchownat` | Change owner/group relative to dirfd |
| 262 | `newfstatat` | Get status relative to dirfd |
| 263 | `unlinkat` | Remove directory entry relative to dirfd |
| 264 | `renameat` | Rename relative to dirfd |
| 265 | `linkat` | Hard link relative to dirfd |
| 266 | `symlinkat` | Create symbolic link relative to dirfd |
| 267 | `readlinkat` | Read link relative to dirfd |
| 268 | `fchmodat` | Change permissions relative to dirfd |
| 269 | `faccessat` | Check permissions relative to dirfd |
| 275 | `splice` | Pipe transfer (stub: `EOPNOTSUPP`) |
| 276 | `tee` | Pipe duplication (stub: `EOPNOTSUPP`) |
| 277 | `sync_file_range` | Synchronize file range (empty implementation) |
| 278 | `vmsplice` | User page → pipe (stub: `EOPNOTSUPP`) |
| 280 | `utimensat` | Set file timestamps |
| 285 | `fallocate` | Preallocate file space |
| 292 | `dup3` | Duplicate fd (with flags) |
| 293 | `pipe2` | Create pipe (with flags) |
| 303 | `name_to_handle_at` | File handle query (stub: `EOPNOTSUPP`) |
| 316 | `renameat2` | Rename with flags |
| 326 | `copy_file_range` | File range copy (stub: `EOPNOTSUPP`) |
| 332 | `statx` | Extended file status query |
| 436 | `close_range` | Batch close fds |
| 437 | `openat2` | openat with resolve flags |
| 439 | `faccessat2` | faccessat variant |
| 452 | `fchmodat2` | fchmodat variant |

#### File Systems and Mounting

| No. | Name | Description |
|-----|------|-------------|
| 137 | `statfs` | Query file system information |
| 138 | `fstatfs` | Query file system information by fd |
| 153 | `vhangup` | Hang up current terminal |
| 162 | `sync` | Global disk synchronization |
| 165 | `mount` | Mount file system / bind mount |
| 166 | `umount2` | Unmount file system |
| 442 | `mount_setattr` | Modify mount attributes (no-op) |

#### Memory Management

| No. | Name | Description |
|-----|------|-------------|
| 9   | `mmap` | Create memory mapping (anonymous/file, `MAP_PRIVATE`/`MAP_SHARED`) |
| 10  | `mprotect` | Modify memory protection attributes |
| 11  | `munmap` | Remove memory mapping |
| 12  | `brk` | Adjust program break |
| 26  | `msync` | Write back mapping to file |
| 27  | `mincore` | Query whether pages are in memory |
| 28  | `madvise` | Memory access advice (empty implementation) |
| 324 | `membarrier` | Memory barrier (empty implementation) |

#### Process and Threads

| No. | Name | Description |
|-----|------|-------------|
| 39  | `getpid` | Get process ID |
| 56  | `clone` | Create task (thread/process, with flags) |
| 57  | `fork` | Duplicate process (copy-on-write) |
| 58  | `vfork` | Duplicate process (parent blocks) |
| 59  | `execve` | Load and execute new program (ELF, including `PT_INTERP`) |
| 60  | `exit` | Exit current thread |
| 61  | `wait4` | Wait for child process and reap |
| 101 | `ptrace` | Process tracing |
| 109 | `setpgid` | Set process group |
| 110 | `getppid` | Get parent process ID |
| 111 | `getpgrp` | Get process group ID |
| 112 | `setsid` | Create new session and become session leader |
| 121 | `getpgid` | Get process group ID of specified process |
| 124 | `getsid` | Get session ID |
| 157 | `prctl` | Process control |
| 158 | `arch_prctl` | Architecture-specific (`ARCH_SET_FS`/`ARCH_GET_FS`) |
| 186 | `gettid` | Get thread ID |
| 218 | `set_tid_address` | Set clear_child_tid |
| 231 | `exit_group` | Exit entire thread group |
| 247 | `waitid` | Wait for child process status |
| 272 | `unshare` | Unshare namespaces/resources |
| 273 | `set_robust_list` | Set robust futex list |
| 308 | `setns` | Join existing namespace |
| 322 | `execveat` | Execute program relative to dirfd |

#### Signals

| No. | Name | Description |
|-----|------|-------------|
| 13  | `rt_sigaction` | Set signal handling action |
| 14  | `rt_sigprocmask` | Set signal mask |
| 15  | `rt_sigreturn` | Return from signal handler |
| 34  | `pause` | Suspend until a signal is received |
| 37  | `alarm` | Set second-level timer alarm |
| 62  | `kill` | Send signal |
| 128 | `rt_sigtimedwait` | Wait for specified signal |
| 131 | `sigaltstack` | Set alternate signal stack |
| 200 | `tkill` | Send signal to a single thread |
| 234 | `tgkill` | Send signal to specified thread in thread group |
| 297 | `rt_tgsigqueueinfo` | Thread-directed signal with data (reuses `tgkill`) |

#### Inter-Process Communication and Events

| No. | Name | Description |
|-----|------|-------------|
| 7   | `poll` | Wait for events on fds |
| 23  | `select` | I/O multiplexing (wait for fd readable/writable/exceptional) |
| 41  | `socket` | Create `AF_UNIX`/`AF_NETLINK` socket |
| 42  | `connect` | Connect socket |
| 43  | `accept` | Accept connection |
| 44  | `sendto` | Send data (with optional destination address) |
| 45  | `recvfrom` | Receive data (with optional source address) |
| 46  | `sendmsg` | Send message (iov + control messages) |
| 47  | `recvmsg` | Receive message (iov + control messages) |
| 48  | `shutdown` | Shut down socket direction |
| 49  | `bind` | Bind address |
| 50  | `listen` | Listen for connections |
| 51  | `getsockname` | Get local address |
| 52  | `getpeername` | Get peer address |
| 53  | `socketpair` | Create connected socket pair |
| 54  | `setsockopt` | Set socket options |
| 55  | `getsockopt` | Get socket options |
| 202 | `futex` | Fast user-space mutex (`FUTEX_WAIT`/`FUTEX_WAKE`) |
| 232 | `epoll_wait` | Wait for epoll events |
| 233 | `epoll_ctl` | Add/modify/remove epoll interest items |
| 254 | `inotify_add_watch` | Add inotify watch |
| 255 | `inotify_rm_watch` | Remove inotify watch |
| 270 | `pselect6` | I/O multiplexing (with signal mask) |
| 271 | `ppoll` | Wait for fd events (with signal mask, nanosecond timeout) |
| 281 | `epoll_pwait` | epoll_wait with signal mask |
| 283 | `timerfd_create` | Create timer fd |
| 286 | `timerfd_settime` | Set timer fd time |
| 287 | `timerfd_gettime` | Get timer fd time |
| 288 | `accept4` | Accept connection (with flags) |
| 289 | `signalfd4` | Create signal fd |
| 290 | `eventfd2` | Create event count fd |
| 291 | `epoll_create1` | Create epoll instance |
| 294 | `inotify_init1` | Create inotify instance |
| 319 | `memfd_create` | Create anonymous memory file |
| 424 | `pidfd_send_signal` | Send signal via pidfd |
| 434 | `pidfd_open` | Open process to get pidfd |
| 441 | `epoll_pwait2` | epoll_pwait with nanosecond timeout |

#### Time

| No. | Name | Description |
|-----|------|-------------|
| 35  | `nanosleep` | High-precision sleep |
| 96  | `gettimeofday` | Get wall-clock time (seconds + microseconds) |
| 164 | `settimeofday` | Set wall-clock time |
| 201 | `time` | Get second-level time |
| 228 | `clock_gettime` | Get specified clock time |
| 229 | `clock_getres` | Get clock resolution |
| 230 | `clock_nanosleep` | Timed sleep |

#### Users and Permissions

| No. | Name | Description |
|-----|------|-------------|
| 102 | `getuid` | Get real user ID |
| 104 | `getgid` | Get real group ID |
| 105 | `setuid` | Set user ID |
| 106 | `setgid` | Set group ID |
| 107 | `geteuid` | Get effective user ID |
| 108 | `getegid` | Get effective group ID |
| 113 | `setreuid` | Set real/effective user ID |
| 114 | `setregid` | Set real/effective group ID |
| 115 | `getgroups` | Get supplementary group list |
| 116 | `setgroups` | Set supplementary group list |
| 117 | `setresuid` | Set real/effective/saved user ID |
| 118 | `getresuid` | Get real/effective/saved user ID |
| 119 | `setresgid` | Set real/effective/saved group ID |
| 120 | `getresgid` | Get real/effective/saved group ID |
| 122 | `setfsuid` | Set file system user ID |
| 123 | `setfsgid` | Set file system group ID |
| 125 | `capget` | Get capability set |
| 126 | `capset` | Set capability set |

#### Resources and Scheduling

| No. | Name | Description |
|-----|------|-------------|
| 97  | `getrlimit` | Get resource limits |
| 98  | `getrusage` | Get resource usage of a process and its children (CPU time) |
| 100 | `times` | Get process time statistics (tms) |
| 140 | `getpriority` | Get process priority |
| 141 | `setpriority` | Set process priority |
| 146 | `sched_get_priority_max` | Scheduling policy priority maximum |
| 147 | `sched_get_priority_min` | Scheduling policy priority minimum |
| 160 | `setrlimit` | Set resource limits |
| 204 | `sched_getaffinity` | Get CPU affinity mask |
| 302 | `prlimit64` | Get/set resource limits |

#### System Information and Management

| No. | Name | Description |
|-----|------|-------------|
| 63  | `uname` | Get system information |
| 99  | `sysinfo` | Get memory/process statistics |
| 103 | `syslog` | Read kernel log (same data source as `/dev/kmsg`) |
| 135 | `personality` | Query/set execution domain |
| 169 | `reboot` | Reboot / power off / halt |
| 170 | `sethostname` | Set hostname |
| 171 | `setdomainname` | Set domain name |
| 318 | `getrandom` | Get random bytes |
| 321 | `bpf` | Stub: `EOPNOTSUPP` |

#### Extended Attributes

| No. | Name | Description |
|-----|------|-------------|
| 188 | `setxattr` | Set extended attribute (stub: `EOPNOTSUPP`) |
| 190 | `fsetxattr` | Set extended attribute by fd (stub: `EOPNOTSUPP`) |
| 191 | `getxattr` | Read extended attribute (returns `ENODATA`) |
| 192 | `lgetxattr` | Read without following symbolic links (`ENODATA`) |
| 193 | `fgetxattr` | Read by fd (`ENODATA`) |
| 194 | `listxattr` | List extended attribute names (returns empty) |
| 195 | `llistxattr` | List without following symbolic links (empty) |
| 196 | `flistxattr` | List by fd (empty) |
| 197 | `removexattr` | Remove extended attribute (stub: `EOPNOTSUPP`) |
| 198 | `lremovexattr` | Remove without following symbolic links (`EOPNOTSUPP`) |
| 199 | `fremovexattr` | Remove by fd (`EOPNOTSUPP`) |

#### Common Constants

| Category | Constants |
|----------|-----------|
| `open` flags | `O_RDONLY` `O_WRONLY` `O_RDWR` `O_CREAT` `O_EXCL` `O_TRUNC` `O_APPEND` `O_NONBLOCK` `O_DIRECTORY` `O_CLOEXEC` |
| `mmap` protection | `PROT_NONE` `PROT_READ` `PROT_WRITE` `PROT_EXEC` |
| `mmap` flags | `MAP_SHARED` `MAP_PRIVATE` `MAP_FIXED` `MAP_ANONYMOUS` |
| `lseek` | `SEEK_SET` `SEEK_CUR` `SEEK_END` |
| `*at` family | `AT_FDCWD` `AT_EMPTY_PATH` `AT_SYMLINK_NOFOLLOW` `AT_REMOVEDIR` |
| Timestamps | `UTIME_NOW` `UTIME_OMIT` |
| `fcntl` | `F_DUPFD` `F_GETFD` `F_SETFD` `F_GETFL` `F_SETFL` `F_GETLK` `F_SETLK` `F_SETLKW` `F_DUPFD_CLOEXEC` `F_SETPIPE_SZ` `F_GETPIPE_SZ` |
| `futex` operations | `FUTEX_WAIT` `FUTEX_WAKE` `FUTEX_REQUEUE` `FUTEX_CMP_REQUEUE` `FUTEX_WAIT_BITSET` `FUTEX_WAKE_BITSET` |
| `clockid` | `CLOCK_REALTIME` `CLOCK_MONOTONIC` `CLOCK_PROCESS_CPUTIME_ID` `CLOCK_REALTIME_COARSE` `CLOCK_MONOTONIC_COARSE` |
| `wait` options | `WNOHANG` |
| `poll` events | `POLLIN` `POLLPRI` `POLLOUT` `POLLERR` `POLLHUP` `POLLNVAL` |
| `epoll` | `EPOLLIN` `EPOLLOUT` `EPOLLERR` `EPOLLHUP` `EPOLLET` `EPOLL_CTL_ADD` `EPOLL_CTL_DEL` `EPOLL_CTL_MOD` |
| `socket` domain/type | `AF_UNIX` `AF_NETLINK` `SOCK_STREAM` `SOCK_DGRAM` `SOCK_NONBLOCK` `SOCK_CLOEXEC` |
| `socket` message flags | `MSG_PEEK` `MSG_DONTWAIT` `MSG_TRUNC` `MSG_CTRUNC` |
| `socket` options | `SOL_SOCKET` `SO_TYPE` `SO_ERROR` `SO_SNDBUF` `SO_RCVBUF` `SO_PASSCRED` `SO_PEERCRED` `SO_SNDTIMEO` `SO_RCVTIMEO` `SO_ACCEPTCONN` |
| `SCM` control messages | `SCM_RIGHTS` `SCM_CREDENTIALS` |
| Signals | `SIGHUP` `SIGINT` `SIGQUIT` `SIGILL` `SIGTRAP` `SIGABRT` `SIGBUS` `SIGFPE` `SIGKILL` `SIGUSR1` `SIGSEGV` `SIGUSR2` `SIGPIPE` `SIGALRM` `SIGTERM` `SIGCHLD` `SIGCONT` `SIGSTOP` `SIGTSTP` `SIGTTIN` `SIGTTOU` `SIGURG` `SIGWINCH` |
| `inotify` events | `IN_ACCESS` `IN_MODIFY` `IN_ATTRIB` `IN_CLOSE_WRITE` `IN_CLOSE_NOWRITE` `IN_OPEN` `IN_MOVED_FROM` `IN_MOVED_TO` `IN_CREATE` `IN_DELETE` `IN_DELETE_SELF` `IN_MOVE_SELF` `IN_Q_OVERFLOW` `IN_IGNORED` `IN_ISDIR` `IN_ONLYDIR` `IN_ONESHOT` `IN_ALL_EVENTS` |
| `errno` | `EPERM` `ENOENT` `ESRCH` `EINTR` `EIO` `EBADF` `ECHILD` `EAGAIN` `ENOMEM` `EACCES` `EFAULT` `EEXIST` `ENODEV` `ENOTDIR` `EISDIR` `EINVAL` `ENFILE` `ENOSPC` `EPIPE` `ERANGE` `ENOSYS` `ENOTEMPTY` `EOPNOTSUPP` `ETIMEDOUT` |

### Kernel Boot Parameters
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
    memory_info_t MemoryInfo;//Memory information
    screen_info_t ScreenInfo;//Screen information
    disk_info_t DiskInfo;//Disk information
    VOID* RSDP;//RSDP address
    SMBIOS_TABLE_ENTRY_POINT *SMBIOS;//SMBIOS entry point address
    EFI_RUNTIME_SERVICES *RuntimeServices;//Runtime services
    UINTN RandomSeed;//Random seed
    UINTN KernelAddress;//Kernel address
    UINTN KernelSize;//Kernel size
    UINTN KernelStackAddress;//Kernel stack address
    UINTN KernelStackSize;//Kernel stack size
    _Bool PrintLog;//Whether to display logs on screen
}__attribute__((packed)) boot_param_t;
```

## Building, Installing, and Running
- All components of this system must be installed on the ESP partition, which must be formatted as FAT32
- Note: This kernel is still in the development stage and is not recommended as the kernel for a primary operating system

### ESP Partition Directory Structure (using the default bootloader)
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

### `init` Loading Order

1. `/sbin/init`

2. `/bin/init`

### Building

Required packages:

- `build-essential`
- `binutils`
- `gcc-x86-64-linux-gnu`

See `make help` for build commands

### Virtual Machine Testing (Optional)

Required packages:

- `coreutils`
- `parted`
- `util-linux`
- `dosfstools`
- `util-linux`
- `udisks2`
- `qemu-system-x86_64`
- Linux kernel `kvm` module
- `OVMF.fd` firmware, must be placed in the source code root directory

## Contributing:
- Liu Chunyi (65%): Lead developer
- DeepSeek V4 (35%): Assistant developer
- Thanks to everyone who contributed to kernel development

## [Open Source License](LICENSE)