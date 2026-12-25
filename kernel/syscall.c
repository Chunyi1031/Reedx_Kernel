// SPDX-License-Identifier: GPL-2.0-only
/**
 * kernel/syscall.c
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#include <syscalls.h>
#include <desc.h>
#include <serial.h>
#include <print.h>
#include <task.h>
#include <klib.h>
#include <mm/vmm.h>
#include <mm/pmm.h>
#include <drives/tty.h>
#include <drives/cdev.h>
#include <drives/blkdev.h>
#include <drives/ps2kbd.h>
#include <idt.h>
#include <fork.h>
#include <fs.h>
#include <vfs.h>
#include <futex.h>
#include <pipe.h>
#include <kstring.h>
#include <poll.h>
#include <anon.h>
#include <inotify.h>
#include <socket.h>
#include <ptrace.h>
#include <signals.h>
#include <rtc.h>
#include <delay.h>
#include <irq.h>
#include <acpi/power.h>

// #define DEBUG_SYSCALL_PROGRAM
#define DEBUG_SYSCALL_PROGRAM_NAME "strace"

static inline uint64_t rdmsr(uint32_t msr){
	uint32_t low, high;
	__asm__ volatile ("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
	return ((uint64_t)high << 32) | low;
}
static inline void wrmsr(uint32_t msr, uint64_t val){
	uint32_t low = (uint32_t)val;
	uint32_t high = (uint32_t)(val >> 32);
	__asm__ volatile ("wrmsr" : : "a"(low), "d"(high), "c"(msr) : "memory");
}

#define IA32_EFER   0xC0000080
#define IA32_STAR   0xC0000081
#define IA32_LSTAR  0xC0000082
#define IA32_FMASK  0xC0000084
#define IA32_FS_BASE 0xC0000100

volatile int cpu_nx_enabled = 0;

static int user_page_ok(uintptr_t va){
    if(!current_task || !current_task->mm)return -1;
    if(va >= USER_VADDR_MAX)return -1;
    uintptr_t page = va & PAGE_MASK;
    uintptr_t *pte = (uintptr_t*)get_pte((uintptr_t)current_task->mm->pgd, page, 0, 0);
    if(pte && ((*pte) & PTE_PRESENT))return 0;
    if(find_vma(current_task->mm, page))return 0;
    if(current_task->mm->brk > current_task->mm->start_brk && va >= current_task->mm->start_brk && va < current_task->mm->brk)return 0;
    return -1;
}

static int user_range_ok(uintptr_t va, uint64_t n){
    uint64_t i = 0;
    while(i < n){
        uintptr_t p = va + i;
        if(user_page_ok(p))return -1;
        uint64_t step = PAGE_SIZE - (p & (PAGE_SIZE - 1));
        if(step > n - i)step = n - i;
        i += step;
    }
    return 0;
}

static int user_page_writable(uintptr_t va){
    if(!current_task || !current_task->mm)return -1;
    if(va >= USER_VADDR_MAX)return -1;
    mm_struct *mm = current_task->mm;
    uintptr_t page = va & PAGE_MASK;
    uintptr_t *pte = (uintptr_t*)get_pte((uintptr_t)mm->pgd, page, 0, 0);
    if(pte && ((*pte) & PTE_PRESENT)){
        if(*pte & (PTE_WRITABLE | PTE_COW))return 0;
        vm_area_t *vma = find_vma(mm, page);
        return (vma && (vma->vm_flags & VM_WRITE)) ? 0 : -1;
    }
    vm_area_t *vma = find_vma(mm, page);
    if(vma)return (vma->vm_flags & VM_WRITE) ? 0 : -1;
    if(mm->brk > mm->start_brk && page >= mm->start_brk && page < mm->brk)return 0;
    return -1;
}

static int user_range_writable(uintptr_t va, uint64_t n){
    uint64_t i = 0;
    while(i < n){
        uintptr_t p = va + i;
        if(user_page_writable(p))return -1;
        uint64_t step = PAGE_SIZE - (p & (PAGE_SIZE - 1));
        if(step > n - i)step = n - i;
        i += step;
    }
    return 0;
}

//从用户空间复制
uint64_t copy_from_user(void *to, const void *from, uint64_t n){
    uintptr_t uaddr = (uintptr_t)from;
    if (n == 0) return 0;
    if (!to || !from) return n;
    if (uaddr >= USER_VADDR_MAX || uaddr + n > USER_VADDR_MAX) return n;
    if (user_range_ok(uaddr, n))return n;
    memcpy(to, from, n);
    return 0;
}

//复制到用户空间
uint64_t copy_to_user(void *to, const void *from, uint64_t n){
    uintptr_t uaddr = (uintptr_t)to;
    if (n == 0) return 0;
    if (!to || !from) return n;
    if (uaddr >= USER_VADDR_MAX || uaddr + n > USER_VADDR_MAX) return n;
    if (user_range_ok(uaddr, n))return n;
    if (user_range_writable(uaddr, n))return n;//写只读映射按EFAULT处理
    memcpy(to, from, n);
    return 0;
}

//填Linux x86_64 struct rusage
static void fill_rusage(long *ru, uint64_t ut_us, uint64_t st_us){
    memset(ru, 0, 18 * sizeof(long));
    ru[0] = (long)(ut_us / 1000000ULL);
    ru[1] = (long)(ut_us % 1000000ULL);
    ru[2] = (long)(st_us / 1000000ULL);
    ru[3] = (long)(st_us % 1000000ULL);
}

//从用户空间拷贝字符串
long strncpy_from_user(char *dst, const void *src, long max){
    uintptr_t uaddr = (uintptr_t)src;
    uintptr_t last_page = (uintptr_t)-1;
    long i = 0;
    if(!dst || !src) return -1;
    while(i < max - 1){
        if(uaddr >= USER_VADDR_MAX) return -1;
        if((uaddr & PAGE_MASK) != last_page){
            last_page = uaddr & PAGE_MASK;
            if(user_page_ok(uaddr)) return -1;
        }
        char c = *(const char*)uaddr;
        dst[i] = c;
        if(c == 0) return i;
        i++;
        uaddr++;
    }
    dst[max - 1] = 0;
    return max - 1;
}

/*
 * int getdents64(unsigned int fd, struct linux_dirent64 *dirp, unsigned int count)
 * 系统调用:getdents64 读取目录项
 */
static long sys_getdents64(long fd, long buf, long count, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task) return -EBADF;
	if(count <= 0) return -EINVAL;
	if(fd < 0 || fd >= MAX_FD || !current_task->files[fd].used) return -EBADF;
	if(count > 32768) count = 32768;
	int pages = (int)((count + 4095) / 4096);
	void *kbuf = Pmm_MallocVirt(pages);
	if(!kbuf) return -ENOMEM;
	int n = FsGetdents(&current_task->files[fd], kbuf, (uint64_t)count);
	if(n < 0){
		Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
		return n;
	}
	if(n > 0 && copy_to_user((void*)buf, kbuf, (uint64_t)n)){
		Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
		return -EFAULT;
	}
	Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
	return n;
}

//判断fd是否为控制台表项
static inline _Bool fd_is_console(long fd){
	if(!current_task || fd < 0 || fd >= MAX_FD)return false;
	fs_file_t *cf = &current_task->files[fd];
	if(!cf->used)return false;
	//fd有inode
	if(cf->inode){
		if((cf->inode->i_mode & S_IFMT) != S_IFCHR)return false;//检查是否为字符文件
		//获取主设备号和次设备号
		uint32_t maj = MAJOR((uint32_t)cf->inode->i_rdev);
		uint32_t min = MINOR((uint32_t)cf->inode->i_rdev);
		if(maj == 5 && (min == 0 || min == 1))return true;
		if(maj == 4)return true;
		return false;
	}
	return !cf->pipe && !cf->anon;//不能为管道和匿名对象
}

static void fs_sync_mapped(long fd){
	if(!current_task || !current_task->mm)return;
	if(fd < 0 || fd >= MAX_FD)return;
	if(!current_task->files[fd].used)return;
	if(current_task->files[fd].anon)return;
	if(!current_task->files[fd].inode)return;
	vmm_sync_file(current_task->mm, &current_task->files[fd]);
}

//从匿名对象读并回写用户缓冲,单次最多8192字节
static long anon_read_user(long fd, long buf, long count){
	if(count <= 0)return 0;
	char sbuf[512];
	long cap = count > 8192 ? 8192 : count;
	char *kb = sbuf;
	int pages = 0;
	if(cap > (long)sizeof(sbuf)){
		pages = (int)((cap + PAGE_SIZE - 1) / PAGE_SIZE);
		kb = (char*)Pmm_MallocVirt(pages);
		if(!kb)return -ENOMEM;
	}
	long n = (long)AnonRead(current_task->files[fd].anon, kb, (uint64_t)cap);
	if(n > 0 && copy_to_user((void*)buf, kb, (unsigned long)n))n = -EFAULT;
	if(pages)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kb), pages);
	return n;
}

//从用户缓冲写匿名对象, 单次最多 8192 字节
static long anon_write_user(long fd, long buf, long count){
	if(count <= 0)return 0;
	char sbuf[512];
	long cap = count > 8192 ? 8192 : count;
	char *kb = sbuf;
	int pages = 0;
	if(cap > (long)sizeof(sbuf)){
		pages = (int)((cap + PAGE_SIZE - 1) / PAGE_SIZE);
		kb = (char*)Pmm_MallocVirt(pages);
		if(!kb)return -ENOMEM;
	}
	long n = -EFAULT;
	if(!copy_from_user(kb, (void*)buf, (unsigned long)cap))n = (long)AnonWrite(current_task->files[fd].anon, kb, (uint64_t)cap);
	if(pages)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kb), pages);
	return n;
}

/*
 * ssize_t read(int fd, void *buf, size_t count)
 * 系统调用:read
 * 读取键盘或文件
 */
static long sys_read(long fd, long buf, long count, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(count < 0)return -EINVAL;
	if(!buf)return -EFAULT;
	//匿名对象读
	if(current_task && (fd >= 0) && (fd < MAX_FD) && current_task->files[fd].anon)return anon_read_user(fd, buf, count);
	//键盘读取
	if((fd == 0 && (!current_task || !current_task->files[0].used)) || (fd_is_console(fd) && (current_task->files[fd].flags & O_ACCMODE) != O_WRONLY)){
		if(count == 0)return 0;
		if(current_task && fd >= 0 && fd < MAX_FD){
			if(current_task->files[fd].flags & O_NONBLOCK)TTY_Flush();//非阻塞只试一次
			else TTY_FlushWait();//先把未解析的终端请求处理掉
		}
		if(current_task && fd >= 0 && fd < MAX_FD && (current_task->files[fd].flags & O_NONBLOCK)){
			_Bool rdy = (current_task->files[fd].tty_mark || TTY_HasResp()) ? TTY_ReadReady() : (Kbd_Available() > 0);
			if(!rdy)return -EAGAIN;
		}
		if(current_task && fd >= 0 && fd < MAX_FD){
			if(count > 1)current_task->files[fd].tty_mark = true;
			if(TTY_HasResp())current_task->files[fd].tty_mark = true;//有终端应答时走行规程返回
			if(current_task->files[fd].tty_mark){
				char lbuf[TTY_LINE_MAX];
				long n = TTY_TermRead(lbuf, count);
				if(n < 0)return n;//-EINTR(Ctrl+C)
				if(n > 0 && copy_to_user((void*)buf, lbuf, (unsigned long)n))return -EFAULT;
				return n;
			}
		}
		sti();
		char kbuf[KEYBOARD_BUFFER_SIZE];
		long total = 0;
		char k0 = GetKey();//阻塞等待至少一个按键
		if(k0 == 0 && SignalPending())return -EINTR;//有信号待投递,中断读取
		if(k0 == '\r' && (g_tty_term.iflag & 0x0100))k0 = '\n';
		kbuf[total++] = k0;
		//一次读完缓冲区中已就绪的多个按键
		while(total < count && total < KEYBOARD_BUFFER_SIZE){
			char c = GetKey_NoBlock();
			if(c == 0)break;
			if(c == '\r' && (g_tty_term.iflag & 0x0100))c = '\n';
			kbuf[total++] = c;
		}
		if(copy_to_user((void*)buf, kbuf, (unsigned long)total))return -EFAULT;//复制到用户空间
		return total;
	}
	//文件读取
	if(!current_task)return -EBADF;
	if(fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	if((current_task->files[fd].flags & O_ACCMODE) == O_WRONLY)return -EBADF;
	fs_sync_mapped(fd);
	long total = 0;
	char kbuf[2048];
	while(total < count) {
		long chunk = count - total;
		if(chunk > (long)sizeof(kbuf))chunk = sizeof(kbuf);
		uint64_t n;
		_Bool stop_after = false;
		//管道读取
		if(current_task->files[fd].pipe){
			struct pipe *pp = (struct pipe*)current_task->files[fd].pipe;
			long pr = pipeRead(pp, kbuf, (uint64_t)chunk, (current_task->files[fd].flags & O_NONBLOCK) ? 1 : 0);
			if(pr <= 0){ if(pr == 0)break; return total ? total : pr; }//已有数据先返回
			n = (uint64_t)pr;
			if(!(pipeReady(pp) & 1))stop_after = true;//管道已空,不再等下一轮
		//文件读取
		}else{
			n = FsRead(&current_task->files[fd], kbuf, (uint64_t)chunk);//读取内容
			if(n == 0)break;//EOF
		}
		if(copy_to_user((char*)buf + total, kbuf, n))return -EFAULT;//复制到用户空间
		total += (long)n;
		if(stop_after)break;
		if(current_task->files[fd].inode){
			uint32_t rd = (uint32_t)current_task->files[fd].inode->i_rdev;
			if(MAJOR(rd) == 1 && MINOR(rd) == 11)break;
		}
	}
	return total;
}

/*
 * ssize_t write(int fd, const void *buf, size_t count)
 * 系统调用：write
 * 写入到TTY或文件
 */
static long sys_write(long fd, long buf, long count, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(count < 0) return -EINVAL;
	if(!buf) return -EFAULT;
	//匿名对象写
	if(current_task && (fd >= 0) && (fd < MAX_FD) && current_task->files[fd].anon)return anon_write_user(fd, buf, count);
	//输出到TTY
	_Bool __con_out = fd_is_console(fd) && (current_task->files[fd].flags & O_ACCMODE) != O_RDONLY;
	if(((fd == 1 || fd == 2) && (!current_task || !current_task->files[fd].used)) || __con_out) {
		char kbuf[512];
		long written = 0;
		while (written < count) {
			long chunk = count - written;
			if(chunk > (long)sizeof(kbuf))chunk = sizeof(kbuf);
			if(copy_from_user(kbuf, (const char*)buf + written, (unsigned long)chunk))return -EFAULT;
			for(long i = 0; i < chunk; i++){
				TTY_PrintChar(kbuf[i], CurrentConsoleStyle.TextColor);
			}
			written += chunk;
		}
		return written;
	}
	//文件写入
	if(!current_task)return -EBADF;
	if(fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	if((current_task->files[fd].flags & O_ACCMODE) == O_RDONLY)return -EBADF;
	long total = 0;
	char kbuf[512];
	while(total < count){
		long chunk = count - total;
		if(chunk > (long)sizeof(kbuf))chunk = sizeof(kbuf);
		if(copy_from_user(kbuf, (const char*)buf + total, (unsigned long)chunk))return -EFAULT;//复制到内核空间
		uint64_t n;
		//管道写入
		if(current_task->files[fd].pipe){
			long pw = pipeWrite((struct pipe*)current_task->files[fd].pipe, kbuf, (uint64_t)chunk, (current_task->files[fd].flags & O_NONBLOCK) ? 1 : 0);
			if(pw == -EPIPE)SignalSend(current_task, SIGPIPE, SI_KERNEL, 0, 0);//写入已断管道，投递SIGPIPE
			if(pw <= 0)return pw < 0 ? pw : -ENOSPC;
			n = (uint64_t)pw;
		//文件写入
		}else{
			n = FsWrite(&current_task->files[fd], kbuf, (uint64_t)chunk);
			if(n == 0)return -ENOSPC;
		}
		total += (long)n;
	}
	return total;
}

/*
 * ssize_t pread64(int fd, void *buf, size_t count, off_t offset)
 * 系统调用:pread64  从offset处读, 不改变文件当前位置
 */
static long sys_pread64(long fd, long buf, long count, long off, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -EBADF;
	if(count < 0)return -EINVAL;
	if(fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	fs_file_t *ff = &current_task->files[fd];
	if((ff->flags & O_ACCMODE) == O_WRONLY)return -EBADF;
	fs_sync_mapped(fd);
	int64_t old_off;
	if(ff->anon)old_off = AnonSeek(ff->anon, 0, SEEK_CUR);
	else old_off = ff->f ? (int64_t)ff->f->f_pos : 0;
	if(ff->anon)AnonSeek(ff->anon, (int64_t)off, SEEK_SET);
	else FsSeek(ff, (int64_t)off, SEEK_SET);
	long total = 0;
	char kbuf[512];
	while(total < count){
		long chunk = count - total;
		if(chunk > (long)sizeof(kbuf))chunk = sizeof(kbuf);
		int64_t n;
		if(ff->anon)n = AnonRead(ff->anon, kbuf, (uint64_t)chunk);
		else n = (int64_t)FsRead(ff, kbuf, (uint64_t)chunk);
		if(n <= 0)break;//EOF
		if(copy_to_user((char*)buf + total, kbuf, (size_t)n)){ total = -EFAULT; break; }
		total += (long)n;
	}
	//恢复原位置
	if(ff->anon)AnonSeek(ff->anon, old_off, SEEK_SET);
	else FsSeek(ff, old_off, SEEK_SET);
	return total;
}

static long sys_pwrite64(long fd, long buf, long count, long off, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -EBADF;
	if(count < 0)return -EINVAL;
	if(fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	fs_file_t *ff = &current_task->files[fd];
	if((ff->flags & O_ACCMODE) == O_RDONLY)return -EBADF;
	if(!ff->anon && !ff->f)return -EINVAL;
	int64_t old_off;
	if(ff->anon)old_off = AnonSeek(ff->anon, 0, SEEK_CUR);
	else old_off = (int64_t)ff->f->f_pos;
	if(ff->anon)AnonSeek(ff->anon, (int64_t)off, SEEK_SET);
	else FsSeek(ff, (int64_t)off, SEEK_SET);
	long total = 0;
	char kbuf[512];
	while(total < count){
		long chunk = count - total;
		if(chunk > (long)sizeof(kbuf))chunk = sizeof(kbuf);
		if(copy_from_user(kbuf, (char*)buf + total, (unsigned long)chunk)){ total = -EFAULT; break; }
		int64_t n;
		if(ff->anon)n = AnonWrite(ff->anon, kbuf, (uint64_t)chunk);
		else n = (int64_t)FsWrite(ff, kbuf, (uint64_t)chunk);
		if(n <= 0){ if(!total)total = (long)n; break; }
		total += (long)n;
	}
	if(ff->anon)AnonSeek(ff->anon, old_off, SEEK_SET);
	else FsSeek(ff, old_off, SEEK_SET);
	return total;
}

//int rt_sigprocmask(int how, const sigset_t *set, sigset_t *oldset, size_t sigsetsize)
static long sys_rt_sigprocmask(long how, long set, long oldset, long sigsetsize, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -ENOSYS;
	(void)sigsetsize;//内核只读前8字节
	uint64_t old = current_task->sigmask;
	if(oldset){
		uint64_t ou = SIGSET_TO_USER(old);//内核掩码转成用户位图
		if(copy_to_user((void*)oldset, &ou, 8))return -EFAULT;
	}
	if(set){
		uint64_t mask;
		if(copy_from_user(&mask, (void*)set, 8))return -EFAULT;
		mask = SIGSET_FROM_USER(mask);//用户位图转成内核掩码
		if(how == SIG_BLOCK)current_task->sigmask |= mask;
		else if(how == SIG_UNBLOCK)current_task->sigmask &= ~mask;
		else if(how == SIG_SETMASK)current_task->sigmask = mask;
		else return -EINVAL;
	}
	return 0;
}

/*
 * int open(const char *pathname, int flags, mode_t mode)
 * 系统调用：open
 * 打开文件
 */
static long sys_open(long path, long flags, long mode, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOENT;
	//复制路径
	char kpath[512];
	if(strncpy_from_user(kpath, (void*)path, 512) < 0)return -EFAULT;
	if(((int)flags & O_TMPFILE) == O_TMPFILE)return -EOPNOTSUPP;//不支持O_TMPFILE, 让调用方用临时文件+rename降级
	//分配文件描述符
	int fd;
	for(fd = 3; fd < MAX_FD; fd++) {
		if(!current_task->files[fd].used)break;
	}
	if (fd >= MAX_FD)return -ENFILE;
	fs_file_t *f = &current_task->files[fd];
	int or = FsOpenMode(kpath, (int)flags, (int)mode, f);//打开文件
    if(or != 0)return or;
    return fd;
}

//关闭单个文件描述符
static void fd_close_one(long fd){
	if(!current_task)return;
	if(fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return;
    if(current_task->files[fd].anon){
        AnonPut(current_task->files[fd].anon);//释放epoll/eventfd等匿名对象
    }else if(current_task->files[fd].pipe){
        pipeCloseEnd((struct pipe*)current_task->files[fd].pipe,(current_task->files[fd].flags & O_ACCMODE) == O_WRONLY);//关闭管道一端
    }else{
        FsClose(&current_task->files[fd]);//普通文件关闭
    }
	//清空文件描述符表项
    current_task->files[fd].used = false;
    current_task->files[fd].pipe = NULL;
    current_task->files[fd].inode = NULL;
    current_task->files[fd].anon = NULL;
}

//复制文件描述符表项
static long fd_dup_to(long oldfd, long newfd){
	if(!current_task)return -EBADF;
	if(oldfd < 0 || oldfd >= MAX_FD)return -EBADF;
	if(newfd < 0 || newfd >= MAX_FD)return -EBADF;
	if(oldfd == newfd)return newfd;
	//如果旧fd未使用
	if(!current_task->files[oldfd].used){
		//小于3的虚拟文件描述符，物化为控制台表项
		if(oldfd < 3){
			fd_close_one(newfd);
			memset(&current_task->files[newfd], 0, sizeof(fs_file_t));
			current_task->files[newfd].used = true;
			current_task->files[newfd].flags = (oldfd == 0) ? O_RDONLY : O_WRONLY;
			return newfd;
		}
		return -EBADF;
	}
	fd_close_one(newfd);//目标已占用则先关闭
	current_task->files[newfd] = current_task->files[oldfd];//复制描述符
	current_task->files[newfd].flags &= ~O_CLOEXEC;
	FileGet(current_task->files[newfd].f);//引用计数增加
	if(current_task->files[newfd].pipe)pipeForkRef((struct pipe*)current_task->files[newfd].pipe,(current_task->files[newfd].flags & O_ACCMODE) == O_WRONLY);
        if(current_task->files[newfd].anon)AnonGet(current_task->files[newfd].anon);//匿名对象共享
	return newfd;
}

/*
 * int close(int fd)
 * 系统调用:close
 * 关闭文件
 */
static long sys_close(long fd, long b, long c, long a4, long a5, long a6){
	(void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if (!current_task) return -EBADF;
	if(fd < 0 || fd >= MAX_FD)return -EBADF;
	if(fd < 3 && !current_task->files[fd].used)return 0;
	if(!current_task->files[fd].used)return -EBADF;
	fd_close_one(fd);
	return 0;
}

/*
 * int pipe2(int fds[2], int flags)
 * 创建管道
 */
static long sys_pipe2(long fds, long flags, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOSYS;
	if(!fds)return -EFAULT;
	//分配文件描述符
	int rfd = -1, wfd = -1;
	for(int i = 3; i < MAX_FD; i++){
		if(!current_task->files[i].used){
			if(rfd < 0){
				rfd = i;
			}else{
				wfd = i;
				break;
			}
		}
	}
	if(wfd < 0)return -ENFILE;
	//创建管道
	struct pipe *p = NULL;
	int rc = pipeCreate(&p, (int)flags);
	if(rc != 0)return rc;
	//初始化文件描述符
	int pflags = 0;
	if(flags & O_CLOEXEC)pflags |= O_CLOEXEC;
	if(flags & O_NONBLOCK)pflags |= O_NONBLOCK;
	memset(&current_task->files[rfd], 0, sizeof(fs_file_t));
	current_task->files[rfd].used = true;
	current_task->files[rfd].pipe = p;
	current_task->files[rfd].flags = O_RDONLY | pflags;
	memset(&current_task->files[wfd], 0, sizeof(fs_file_t));
	current_task->files[wfd].used = true;
	current_task->files[wfd].pipe = p;
	current_task->files[wfd].flags = O_WRONLY | pflags;
	//输出到用户空间
	int out[2] = {rfd, wfd};
	if(copy_to_user((void*)fds, out, sizeof(out)))return -EFAULT;
	return 0;
}

/*
 * int pipe(int fds[2])
 */
static long sys_pipe(long fds, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	return sys_pipe2(fds, 0, 0, 0, 0, 0);
}

/*
 * int dup(int oldfd)
 * 复制描述符到最小空闲fd
 */
static long sys_dup(long oldfd, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	if(oldfd < 0 || oldfd >= MAX_FD)return -EBADF;
	if(!current_task->files[oldfd].used && oldfd >= 3)return -EBADF;
	for(int i = 0; i < MAX_FD; i++){
		if(!current_task->files[i].used)return fd_dup_to(oldfd, i);
	}
	return -ENFILE;
}

/*
 * int dup2(int oldfd, int newfd)
 * 复制描述符到指定位置(覆盖已有描述符)
 */
static long sys_dup2(long oldfd, long newfd, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	return fd_dup_to(oldfd, newfd);
}

/*
 * int dup3(int oldfd, int newfd, int flags)
 */
static long sys_dup3(long oldfd, long newfd, long flags, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(oldfd == newfd)return -EINVAL;
	if(flags & ~(long)O_CLOEXEC)return -EINVAL;
    long r = fd_dup_to(oldfd, newfd);
    if(r >= 0 && (flags & O_CLOEXEC))current_task->files[newfd].flags |= O_CLOEXEC;
    return r;
}

/*
 * int memfd_create(const char *name, unsigned int flags)
 */
#define MFD_CLOEXEC       0x0001
#define MFD_ALLOW_SEALING 0x0002
#define MFD_EXEC          0x0010
#define MFD_NOEXEC_SEAL   0x0008

static long sys_memfd_create(long name, long flags, long a3, long a4, long a5, long a6){
	(void)name; (void)a3; (void)a4; (void)a5; (void)a6;
	(void)MFD_ALLOW_SEALING; (void)MFD_EXEC; (void)MFD_NOEXEC_SEAL;
	return AnonMemFd((flags & MFD_CLOEXEC) ? O_CLOEXEC : 0);
}

/*
 * int mount(const char *source, const char *target, const char *type,unsigned long flags, const void *data)
 */
#define MS_MOUNT_REMOUNT 32
#define MS_MOUNT_BIND    4096
#define MS_MOUNT_REC     16384

/*
 * int mount(const char *source, const char *target, const char *filesystemtype,
 *           unsigned long mountflags, const void *data)
 */
static int procfd_target(const char *path, int *out){
    if(!path || !out)return -1;
    const char *p = path;
    if(p[0]!='/'||p[1]!='p'||p[2]!='r'||p[3]!='o'||p[4]!='c'||p[5]!='/')return -1;
    p += 6;
    if(p[0]=='s'&&p[1]=='e'&&p[2]=='l'&&p[3]=='f'&&p[4]=='/')p += 5;
    else if(p[0]>='0'&&p[0]<='9'){
        int pid = 0;
        while(*p>='0'&&*p<='9'){ pid = pid * 10 + (*p - '0'); if(pid > 1000000)return -1; p ++; }
        if(!current_task || pid != (int)current_task->pid)return -1;
        if(p[0]!='/')return -1;
        p += 1;
        if(!(p[0]=='t'&&p[1]=='a'&&p[2]=='s'&&p[3]=='k'&&p[4]=='/'))return -1;
        p += 5;
        int tid = 0;
        while(*p>='0'&&*p<='9'){ tid = tid * 10 + (*p - '0'); p ++; }
        if(!tid || tid != (int)current_task->pid)return -1;
        if(p[0]!='/')return -1;
        p += 1;
    }else return -1;
    if(p[0]!='f'||p[1]!='d'||p[2]!='/')return -1;
    p += 3;
    if(*p<'0'||*p>'9')return -1;
    int n = 0;
    while(*p>='0'&&*p<='9'){ n = n * 10 + (*p - '0'); if(n >= MAX_FD)return -1; p ++; }
    if(*p)return -1;
    *out = n;
    return 0;
}

static long sys_mount(long source, long target, long fstype, long flags, long data, long a6){
    (void)data; (void)a6;
    if(!current_task)return -EPERM;
    if(!target)return -EFAULT;
    char ktarget[256],ksource[256],ktype[64];
    if(strncpy_from_user(ktarget, (void*)target, 256) < 0)return -EFAULT;
    ksource[0] = 0;
    if(source){
        if(strncpy_from_user(ksource, (void*)source, 256) < 0)return -EFAULT;
    }
    ktype[0] = 0;
    if(fstype && strncpy_from_user(ktype, (void*)fstype, 64) < 0){
        ktype[0] = 0;
    }
    if((flags & MS_MOUNT_BIND) && !(flags & MS_MOUNT_REMOUNT)){
        if(!ksource[0]){ VfsMountSeqBump(); return 0; }
        int nfd = -1;
        long br;
        if(procfd_target(ktarget, &nfd) == 0){
            if(nfd < 0 || nfd >= MAX_FD || !current_task->files[nfd].used)return -EBADF;
            struct dentry *d = current_task->files[nfd].dentry;
            struct vfsmount *m = current_task->files[nfd].mnt;
            br = (!d || !m) ? -EBADF : FsBindMountAt(ksource, m, d, 0);
        }else{
            br = FsBindMount(ksource, ktarget, 0);
        }
        return br;
    }
    if(flags & MS_MOUNT_REMOUNT){ VfsMountSeqBump(); return 0; }//重挂载只改标志, 挂载表结构不变
    if(!ktype[0]){ VfsMountSeqBump(); return 0; }//MS_SLAVE/MS_MOVE 等传播操作保持成功
    if(strcmp(ktype, "vfat") == 0 || strcmp(ktype, "msdos") == 0 || strcmp(ktype, "fat") == 0){
        if(!ksource[0])return -EINVAL;
        long vr = FsMountVfat(ksource, ktarget);
        if(vr == 0)PollWakeAll();//唤醒等待挂载表变化的epoll
        return vr;
    }
    if(strcmp(ktype, "ext2") == 0){ VfsMountSeqBump(); return 0; }
    int nfd = -1;
    if(procfd_target(ktarget, &nfd) == 0){
        if(nfd < 0 || nfd >= MAX_FD || !current_task->files[nfd].used)return -EBADF;
        struct dentry *d = current_task->files[nfd].dentry;
        struct vfsmount *m = current_task->files[nfd].mnt;
        if(!d || !m)return -EBADF;
        int mr = VfsMountNew(m, d, ktype);
        if(mr)printk(PRINTK_WARNING"vfs: mount '%s' on fd %d failed %d", ktype, nfd, mr);
        else PollWakeAll();//唤醒等待挂载表变化的epoll
        return mr;
    }
    long fr = FsMount(ktype, ktarget);
    if(fr == 0)PollWakeAll();//唤醒等待挂载表变化的epoll
    return fr;
}

/*
 * int vhangup(void)
 * 挂断当前终端上的所有进程
 */
static long sys_vhangup(long a1, long a2, long a3, long a4, long a5, long a6){
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	return 0;
}

/*
 * int umount2(const char *target, int flags)
 */
static long sys_umount2(long target, long flags, long a3, long a4, long a5, long a6){
	(void)flags; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	if(!target)return -EFAULT;
	char ktarget[256];
	if(strncpy_from_user(ktarget, (void*)target, 256) < 0)return -EFAULT;
    long r = FsUmount(ktarget);
    if(r == 0)PollWakeAll();//唤醒等待挂载表变化的 epoll
    return r;
}

/*
 * int mount_setattr(int dirfd, const char *path, unsigned int flags, struct mount_attr *attr, size_t size)
 */
static long sys_mount_setattr(long dirfd, long path, long flags, long attr, long size, long a6){
	(void)dirfd; (void)path; (void)flags; (void)attr; (void)size; (void)a6;
	if(!current_task)return -EPERM;
	return 0;
}

/*
 * int mkdir(const char *pathname, mode_t mode)
 */
static long sys_mkdir(long path, long mode, long unused, long a4, long a5, long a6){
	(void)unused; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOENT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	long mr = FsMkdir(kpath, (int)mode);
	return mr;
}

/*
 * int truncate(const char *path, off_t length)
 */
static long sys_truncate(long path, long length, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOENT;
	if(length < 0)return -EINVAL;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	return FsTruncatePath(kpath, (uint64_t)length);
}

/*
 * int ftruncate(int fd, off_t length)
 */
static long sys_ftruncate(long fd, long length, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(length < 0)return -EINVAL;
	if(!current_task || fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	if(current_task->files[fd].anon)return AnonTruncate(current_task->files[fd].anon, (uint64_t)length);//匿名内存文件可直接截断
	//控制台/管道等无存储节点的 fd 不支持截断
	if(!current_task->files[fd].inode || current_task->files[fd].pipe)return -EINVAL;
	return FsTruncate(&current_task->files[fd], (uint64_t)length);
}

/*
 * int fsync(int fd) / int fdatasync(int fd)
 * write() 已经把数据直接写到设备(AHCI/ATA 驱动同步等完成), 没有写回缓存,
 * 所以这里校验一下fd就可以直接成功。
 * (nano 存盘时会调它, 不实现就会报 "Function not implemented")
 */
static long sys_fsync(long fd, long b, long c, long a4, long a5, long a6){
	(void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(fd < 0)return -EBADF;
	if(fd >= 3){
		if(!current_task || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	}
	if(current_task && current_task->mm && fd < MAX_FD)vmm_sync_file(current_task->mm, &current_task->files[fd]);
	FsSync();
	return 0;
}

/*
 * int sysinfo(struct sysinfo *info)
 */
typedef struct ksysinfo {
	long          uptime;
	unsigned long loads[3];
	unsigned long totalram;
	unsigned long freeram;
	unsigned long sharedram;
	unsigned long bufferram;
	unsigned long totalswap;
	unsigned long freeswap;
	uint16_t      procs;
	uint16_t      pad;
	unsigned long totalhigh;
	unsigned long freehigh;
	uint32_t      mem_unit;
} ksysinfo_t;

static long sys_sysinfo(long info, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!info)return -EFAULT;
	ksysinfo_t si;
	memset(&si, 0, sizeof(si));
	si.uptime   = (long)(SYSTEM_TimerTicks / 100u);
	si.totalram = (unsigned long)GetMemoryTotalSize();
	si.freeram  = (unsigned long)PmmFreeSize();
	si.mem_unit = 1;
	si.procs    = 1;
	if(copy_to_user((void*)info, &si, sizeof(si)))return -EFAULT;
	return 0;
}

/*
 * int sethostname(const char *name, size_t len)
 * int setdomainname(const char *name, size_t len)
 */
static long set_uts_field(char *dst, int dstsz, long name, long len){
	if(!name)return -EINVAL;
	if(len < 0 || len > dstsz - 1)return -EINVAL;
	char buf[65];
	if(copy_from_user(buf, (void*)name, (unsigned long)len))return -EFAULT;
	buf[len] = 0;
	memcpy(dst, buf, (size_t)len + 1);
	return 0;
}

static long sys_sethostname(long name, long len, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return set_uts_field(system_utsname.nodename, (int)sizeof(system_utsname.nodename), name, len);
}

static long sys_setdomainname(long name, long len, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return set_uts_field(system_utsname.domainname, (int)sizeof(system_utsname.domainname), name, len);
}

/*
 * int sync(void)
 * 把所有文件系统的脏数据刷回磁盘
 */
static long sys_sync(long a1, long a2, long a3, long a4, long a5, long a6){
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	FsSync();
	return 0;
}

/*
 * int statfs(const char *path, struct statfs *buf)
 */
static long sys_statfs(long path, long buf, long a3, long a4, long a5, long a6){
    (void)a3; (void)a4; (void)a5; (void)a6;
    if(!current_task)return -EPERM;
    if(!path || !buf)return -EFAULT;
    char kpath[256];
    if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
    kstatfs_t st;
    int r = FsStatFs(kpath, &st);
    if(r)return r;
    if(copy_to_user((void*)buf, &st, sizeof(st)))return -EFAULT;
    return 0;
}

/*
 * int fstatfs(int fd, struct statfs *buf)
 */
static long sys_fstatfs(long fd, long buf, long a3, long a4, long a5, long a6){
    (void)a3; (void)a4; (void)a5; (void)a6;
    if(!current_task || fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
    if(!buf)return -EFAULT;
    struct inode *inode = current_task->files[fd].inode;
    kstatfs_t st;
    FsFillStatFs(inode ? inode->i_sb : NULL, &st);
    if(copy_to_user((void*)buf, &st, sizeof(st)))return -EFAULT;
    return 0;
}

/*
 * int chmod(const char *path, mode_t mode)
 * int fchmod(int fd, mode_t mode)
 * int fchmodat(int dirfd, const char *pathname, mode_t mode, int flags)
 * FAT32 没有权限位, 当成功处理(否则程序会因 ENOSYS 报错)
 */
/*
 * int chmod(const char *path, mode_t mode)
 * 按路径修改权限位
 */
static long sys_chmod(long path, long mode, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	return FsChmod(kpath, (uint16_t)((long)mode & 07777));
}

/*
 * int fchmod(int fd, mode_t mode)
 * 按fd修改权限位
 */
static long sys_fchmod(long fd, long mode, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return FsChmodFd((int)fd, (uint16_t)((long)mode & 07777));
}

static long at_full_path(long dirfd, const char *kpath, char *out, int outsz);//把fd相对路径拼成完整路径

/*
 * int fchmodat(int dirfd, const char *pathname, mode_t mode, int flags)
 * 按fd相对路径修改权限位
 */
static long sys_fchmodat(long dirfd, long path, long mode, long flags, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -EPERM;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath,(void*)path, 256) < 0)return -EFAULT;
	long r;
	if((flags & AT_EMPTY_PATH) && !kpath[0])
		r = FsChmodFd((int)dirfd, (uint16_t)((long)mode & 07777));
	else{
		char full[512];
		long fr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
		if(fr == 0) r = FsChmod(full, (uint16_t)((long)mode & 07777));
		else if(fr == -ENOSYS)r = FsChmod(kpath, (uint16_t)((long)mode & 07777));
		else r = fr;
	}
	return r;
}

static long do_chown(const char *path, long uid, long gid, int follow){
	return FsChown(path, (uint32_t)uid, (uint32_t)gid, follow);
}

/*
 * int chown(const char *path, uid_t uid, gid_t gid)
 * 按路径改属主属组
 */
static long sys_chown(long path, long uid, long gid, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	return do_chown(kpath, uid, gid, 1);
}

/*
 * int lchown(const char *path, uid_t uid, gid_t gid)
 * 不跟随符号链接
 */
static long sys_lchown(long path, long uid, long gid, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	return do_chown(kpath, uid, gid, 0);
}

/*
 * int fchown(int fd, uid_t uid, gid_t gid)
 * 按fd改属主属组
 */
static long sys_fchown(long fd, long uid, long gid, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return FsChownFd((int)fd, (uint32_t)uid, (uint32_t)gid);
}

/*
 * int fchownat(int dirfd, const char *path, uid_t uid, gid_t gid, int flags)
 * 按fd相对路径改属主属组
 */
static long sys_fchownat(long dirfd, long path, long uid, long gid, long flags, long a6){
	(void)a6;
	if(!current_task)return -EPERM;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	long r;
	if((flags & AT_EMPTY_PATH) && !kpath[0]){
		r = FsChownFd((int)dirfd, (uint32_t)uid, (uint32_t)gid);
	}else{
		int follow = ((long)flags & AT_SYMLINK_NOFOLLOW) ? 0 : 1;
		char full[512];
		long fr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
		if(fr == 0)r = do_chown(full, uid, gid, follow);
		else if(fr == -ENOSYS)r = do_chown(kpath, uid, gid, follow);
		else r = fr;
	}
	return r;
}

/*
 * int mknod(const char *path, mode_t mode, dev_t dev) / mknodat
 * 建设备节点
 */
static long at_split(long dirfd, const char *kpath, struct dentry **dir, char *name, int namesz);

static long sys_mknod(long path, long mode, long dev, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	if(!CredIsRoot(CurrentCred()))return -EPERM;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	return FsMknod(kpath, (uint16_t)mode, (uint32_t)dev);
}

static long sys_mknodat(long dirfd, long path, long mode, long dev, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -EPERM;
	if(!CredIsRoot(CurrentCred()))return -EPERM;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	struct dentry *dir = NULL;
	char name[MAX_NAME];
	long r = at_split(dirfd, kpath, &dir, name, MAX_NAME);
	if(r < 0 && r != -ENOSYS)return r;
	if(r == -ENOSYS){
		if((int)dirfd != AT_FDCWD && kpath[0] != '/'){
			char full[512];
			long fr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
			if(fr == 0)return FsMknod(full, (uint16_t)mode, (uint32_t)dev);
			if(fr != -ENOSYS)return fr;
		}
		return FsMknod(kpath, (uint16_t)mode, (uint32_t)dev);
	}
	return FsMknodAt(dir, name, (uint16_t)mode, (uint32_t)dev);
}

/*
 * mode_t umask(mode_t mask)
 * 返回旧掩码
 */
static long sys_umask(long mask, long b, long c, long a4, long a5, long a6){
	(void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return 0;
	long prev = (long)current_task->cred.umask;
	current_task->cred.umask = (uint32_t)mask & 0777;
	return prev;
}

/*
 * int rmdir(const char *pathname)
 */
static long sys_rmdir(long path, long b, long c, long a4, long a5, long a6){
	(void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOENT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	return FsUnlink(kpath,1);
}

/*
 * int unlink(const char *pathname)
 */
static long sys_unlink(long path, long b, long c, long a4, long a5, long a6){
	(void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOENT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	return FsUnlink(kpath,0);
}

/*
 * int rename(const char *oldpath, const char *newpath)
 * 系统调用:rename
 */
static long sys_rename(long oldpath, long newpath, long c, long a4, long a5, long a6){
	(void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOENT;
	char kold[256], knew[256];
	if(strncpy_from_user(kold, (void*)oldpath, 256) < 0)return -EFAULT;
	if(strncpy_from_user(knew, (void*)newpath, 256) < 0)return -EFAULT;
	return FsRename(kold, knew,0);
}

//从用户态拷路径到内核缓冲
static long at_read_path(long path, char *kbuf, int bufsz){
	if(!path)return -EFAULT;
	long n = strncpy_from_user(kbuf, (void*)path, bufsz);
	if(n < 0)return -EFAULT;
	if(n >= bufsz - 1){
		char c = 0;
		if(copy_from_user(&c, (const char*)path + (bufsz - 1), 1))return -EFAULT;
		if(c)return -ENAMETOOLONG;
	}
	if(kbuf[0] == '\0')return -ENOENT;
	return 0;
}
static long at_read_path_allow_empty(long path, char *kbuf, int bufsz){
	if(!path)return -EFAULT;
	long n = strncpy_from_user(kbuf, (void*)path, bufsz);
	if(n < 0)return -EFAULT;
	if(n >= bufsz - 1){
		char c = 0;
		if(copy_from_user(&c, (const char*)path + (bufsz - 1), 1))return -EFAULT;
		if(c)return -ENAMETOOLONG;
	}
	return 0;
}
static long at_split(long dirfd, const char *kpath, struct dentry **dir, char *name, int namesz){
	if((int)dirfd == AT_FDCWD || kpath[0] == '/')return -ENOSYS;
	//去掉尾部斜杠
	int len = (int)strlen(kpath);
	while(len > 1 && kpath[len - 1] == '/')len--;
	if(len <= 0 || len >= namesz)return -ENOSYS;
	for(int j = 0; j < len; j++)if(kpath[j] == '/')return -ENOSYS;//多级相对名无法从fd精确拼接
	if(!current_task || dirfd < 0 || dirfd >= MAX_FD || !current_task->files[dirfd].used)return -EBADF;
	struct dentry *d = FsDirOfFd((int)dirfd);
	if(!d)return -ENOTDIR;
	memcpy(name, kpath, (size_t)len);
	name[len] = '\0';
	*dir = d;
	return 0;
}

//路径里是否包含'/'
static int at_has_slash(const char *p){
	while(*p){
		if(*p == '/')return 1;
		p ++;
	}
	return 0;
}

static long at_full_path(long dirfd, const char *kpath, char *out, int outsz){
	if((int)dirfd == AT_FDCWD || kpath[0] == '/')return -ENOSYS;
	if(!current_task || dirfd < 0 || dirfd >= MAX_FD || !current_task->files[dirfd].used)return -EBADF;
	struct dentry *d = FsDirOfFd((int)dirfd);
	if(!d)return -ENOTDIR;
	struct path p;
	p.dentry = d;
	p.mnt = current_task->files[dirfd].mnt;
	int n = d_path(&p, out, outsz);
	if(n < 0)return n;
	int len = (int)strlen(kpath);
	if(n + 1 + len >= outsz)return -ERANGE;
	if(!(n == 1 && out[0] == '/'))out[n ++] = '/';
	memcpy(out + n, kpath, (size_t)len + 1);
	return 0;
}

/*
 * renameat/renameat2共用实现
 */
static long do_renameat(long olddirfd, long oldpath, long newdirfd, long newpath, long flags){
	if(!current_task)return -ENOENT;
	char kold[256], knew[256];
	long pr = at_read_path(oldpath, kold, 256);
	if(pr)return pr;
	pr = at_read_path(newpath, knew, 256);
	if(pr)return pr;
	struct dentry *odir = NULL,*ndir = NULL;
	char oname[MAX_NAME], nname[MAX_NAME];
	long r = at_split(olddirfd, kold, &odir, oname, MAX_NAME);
	if(r < 0 && r != -ENOSYS)return r;
	long r2 = at_split(newdirfd, knew, &ndir, nname, MAX_NAME);
	if(r2 < 0 && r2 != -ENOSYS)return r2;
	long rr;
	if(r == -ENOSYS || r2 == -ENOSYS){
		char ofull[512], nfull[512];
		const char *ouse = kold, *nuse = knew;
		if((int)olddirfd != AT_FDCWD && kold[0] != '/'){
			long fr = at_full_path(olddirfd, kold, ofull, (int)sizeof(ofull));
			if(fr == 0)ouse = ofull;
			else if(fr != -ENOSYS)return fr;
		}
		if((int)newdirfd != AT_FDCWD && knew[0] != '/'){
			long fr = at_full_path(newdirfd, knew, nfull, (int)sizeof(nfull));
			if(fr == 0)nuse = nfull;
			else if(fr != -ENOSYS)return fr;
		}
		rr = FsRename(ouse, nuse, (int)flags);
	}else rr = FsRenameAt(odir, oname, ndir, nname, (int)flags);
	return rr;
}

/*
 * int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath)
 */
static long sys_renameat(long olddirfd, long oldpath, long newdirfd, long newpath, long a5, long a6){
	(void)a5; (void)a6;
	return do_renameat(olddirfd, oldpath, newdirfd, newpath, 0);
}

/*
 * int mkdirat(int dirfd, const char *path, mode_t mode)
 */
static long sys_mkdirat(long dirfd, long path, long mode, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EINVAL;
	char kpath[256];
	long pr = at_read_path(path, kpath, 256);
	if(pr)return pr;
	struct dentry *dir = NULL;
	char name[MAX_NAME];
	long r = at_split(dirfd, kpath, &dir, name, MAX_NAME);
	if(r < 0 && r != -ENOSYS)return r;
	if(r == -ENOSYS){
		if((int)dirfd != AT_FDCWD && kpath[0] != '/'){
			char full[512];
			long fr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
			if(fr == 0)return FsMkdir(full, (int)mode);
			if(fr != -ENOSYS)return fr;
		}
		return sys_mkdir(path, mode, 0, 0, 0, 0);
	}
	long fr = FsMkdirAt(dir, name, (int)mode);
	return fr;
}

/*
 * int unlinkat(int dirfd, const char *path, int flags)
 */
static long sys_unlinkat(long dirfd, long path, long flags, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EINVAL;
	char kpath[256];
	long pr = at_read_path(path, kpath, 256);
	if(pr)return pr;
	struct dentry *dir = NULL;
	char name[MAX_NAME];
	long r = at_split(dirfd, kpath, &dir, name, MAX_NAME);
	if(r < 0 && r != -ENOSYS)return r;
	if(r == -ENOSYS){
		if((int)dirfd != AT_FDCWD && kpath[0] != '/'){
			char full[512];
			long fr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
			if(fr == 0)return FsUnlink(full, (flags & AT_REMOVEDIR) ? 1 : 0);
			if(fr != -ENOSYS)return fr;
		}
		if(flags & AT_REMOVEDIR)return sys_rmdir(path, 0, 0, 0, 0, 0);
		return sys_unlink(path, 0, 0, 0, 0, 0);
	}
	return FsUnlinkAt(dir,name,((flags & AT_REMOVEDIR) ? 1 : 0));
}

/*
 * int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags)
 */
static long sys_renameat2(long olddirfd, long oldpath, long newdirfd, long newpath, long flags, long a6){
	(void)a6;
	if(flags & ~RENAME_NOREPLACE)return -ENOSYS;//不支持EXCHANGE/WHITEOUT
	return do_renameat(olddirfd, oldpath, newdirfd, newpath, flags);
}

/*
 * off_t lseek(int fd, off_t offset, int whence)
 * 系统调用:lseek
 * 移动文件指针
 */
static long sys_lseek(long fd, long off, long whence, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if (!current_task) return -EBADF;
	if (fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	if(current_task->files[fd].anon)return (long)AnonSeek(current_task->files[fd].anon, off, (int)whence);//匿名内存文件自带缓冲区,直接定位
	//管道与没有打开描述的设备不可定位
	if(current_task->files[fd].pipe)return -ESPIPE;
	if(!current_task->files[fd].f)return -ESPIPE;
	int r = FsSeek(&current_task->files[fd], off, (int)whence);
	if (r < 0) return -EINVAL;
	return r;
}
/*DeepSeek V4 Flash*/
/*
 * int lstat(const char *path, struct stat *buf)
 * 不跟随末段符号链接,给出链接自身的信息
 */
static long sys_lstat(long path, long buf, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOSYS;
	if(!path || !buf)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	stat_t st;
	memset(&st,0,sizeof(st));
	long r = FsLstat(kpath,&st);
	if(r)return r;
	if(copy_to_user((void*)buf, &st, sizeof(st)))return -EFAULT;
	return 0;
}

/*
 * int stat(const char *path, struct stat *buf)
 */
static long sys_newstat(long path, long buf, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOSYS;
	if(!path || !buf)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	stat_t st;
	long r = FsStat(kpath,&st);
	if(r)return r;
	if(copy_to_user((void*)buf, &st, sizeof(st)))return -EFAULT;
	return 0;
}

/*
 * int openat(int dirfd, const char *path, int flags, mode_t mode)
 */
static long sys_openat(long dirfd, long path, long flags, long mode, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -ENOENT;
	if(((int)flags & O_TMPFILE) == O_TMPFILE)return -EOPNOTSUPP;
	char kpath[512];
	long pr = at_read_path(path, kpath, 512);
	if(pr)return pr;
	long oret;
	if((int)dirfd != AT_FDCWD && kpath[0] != '/'){
		char full[1024];
		long fr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
		if(fr == 0){
			int fd;
			for(fd = 3; fd < MAX_FD; fd++){
				if(!current_task->files[fd].used)break;
			}
			if(fd >= MAX_FD)return -ENFILE;
			int or = FsOpenMode(full, (int)flags, (int)mode, &current_task->files[fd]);
			if(or != 0)oret = or;
			else oret = fd;
			return oret;
		}
		if(fr != -ENOSYS)return fr;
	}
	struct dentry *dir = NULL;
	char name[MAX_NAME];
	long r = at_split(dirfd, kpath, &dir, name, MAX_NAME);
	if(r < 0 && r != -ENOSYS)return r;
	if(r == -ENOSYS)return sys_open(path, flags, mode, 0, 0, 0);//绝对路径 / 相对CWD
	//dirfd + 单级相对名: 直接在该目录下打开
	int fd;
	for(fd = 3; fd < MAX_FD; fd++){
		if(!current_task->files[fd].used)break;
	}
	if(fd >= MAX_FD)return -ENFILE;
	fs_file_t *f = &current_task->files[fd];
	int or = FsOpenAtMode(dir,name,(int)flags,(int)mode,f);
	if(or != 0)return or;
	if(!f->mnt){
		f->mnt = current_task->files[dirfd].mnt;
		if(f->f)f->f->f_path.mnt = f->mnt;
	}
	return fd;
}

/*
 * long openat2(int dirfd, const char *pathname, struct open_how *how, size_t size)
 */
struct open_how_k {
	uint64_t flags;
	uint64_t mode;
	uint64_t resolve;
};

static long sys_openat2(long dirfd, long path, long how, long size, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -EINVAL;
	if(!path || !how)return -EFAULT;
	if(size < 8 || size > 4096)return -EINVAL;
	struct open_how_k h;
	memset(&h, 0, sizeof(h));
	uint64_t n = (uint64_t)size;
	if(n > sizeof(h))n = sizeof(h);
	if(copy_from_user(&h, (void*)how, n))return -EFAULT;
	return sys_openat(dirfd, path, (long)h.flags, (long)h.mode, 0, 0);
}

/*
 * int newfstatat(int dirfd, const char *path, struct stat *buf, int flags)
 */
static long sys_newfstat(long fd, long buf, long a3, long a4, long a5, long a6);//前向声明
static long sys_newfstatat(long dirfd, long path, long buf, long flags, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -EBADF;
	if(!path || !buf)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	if(kpath[0] == '\0'){
		if(!(flags & AT_EMPTY_PATH))return -ENOENT;
		return sys_newfstat(dirfd, buf, 0, 0, 0, 0);
	}
	//不跟随末段符号链接
	if((flags & AT_SYMLINK_NOFOLLOW) && (int)dirfd == AT_FDCWD){
		stat_t st;
		long r = FsLstat(kpath, &st);
		if(r)return r;
		if(copy_to_user((void*)buf, &st, sizeof(st)))return -EFAULT;
		return 0;
	}
	if((int)dirfd != AT_FDCWD && kpath[0] != '/'){
		if(at_has_slash(kpath)){
			char full[512];
			long lr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
			if(lr == 0){
				stat_t st;
				long r = (flags & AT_SYMLINK_NOFOLLOW) ? FsLstat(full, &st) : FsStat(full, &st);
				if(r)return r;
				if(copy_to_user((void*)buf, &st, sizeof(st)))return -EFAULT;
				return 0;
			}
			if(lr != -ENOSYS)return lr;
		}
		struct dentry *dir = FsDirOfFd((int)dirfd);
		if(!dir)return -ENOTDIR;
		stat_t st;
		long r = FsStatAt(dir,kpath,&st);
		if(r != 0)return r;
		if(copy_to_user((void*)buf, &st, sizeof(st)))return -EFAULT;
		return 0;
	}
	return sys_newstat(path, buf, 0, 0, 0, 0);
}

//把fd的stat信息填进内核stat_t
static long stat_of_fd(long fd, stat_t *st){
	if(!current_task)return -EBADF;
	if(fd < 0 || fd >= MAX_FD)return -EBADF;
	if(fd < 3 && !current_task->files[fd].used){
		memset(st, 0, sizeof(*st));
		st->st_dev = 1;
		st->st_ino = 0x10000000ULL + (uint64_t)fd;
		st->st_nlink = 1;
		st->st_mode = S_IFCHR | 0666;
		st->st_rdev = MKDEV(4, 1);
		st->st_blksize = 512;
		uint64_t now = rtc_get_epoch();
		st->st_atime = (int64_t)now;
		st->st_mtime = (int64_t)now;
		st->st_ctime = (int64_t)now;
		return 0;
	}
	if(!current_task->files[fd].used)return -EBADF;
	if(current_task->files[fd].pipe){
		memset(st, 0, sizeof(*st));
		st->st_dev = 1;
		st->st_ino = 0x20000000ULL + (uint64_t)pipeIno((struct pipe*)current_task->files[fd].pipe);
		st->st_nlink = 1;
		st->st_mode = S_IFIFO | 0600;
		st->st_blksize = 4096;
		uint64_t now = rtc_get_epoch();
		st->st_atime = (int64_t)now;
		st->st_mtime = (int64_t)now;
		st->st_ctime = (int64_t)now;
		return 0;
	}
	//匿名对象,按实际类型报属性
	if(current_task->files[fd].anon){
		anon_obj_t *ao = (anon_obj_t*)current_task->files[fd].anon;
		memset(st, 0, sizeof(*st));
		st->st_dev = 1;
		st->st_ino = 0x30000000ULL + (uint64_t)AnonIno(current_task->files[fd].anon);
		st->st_nlink = 1;
		st->st_blksize = 4096;
		if(ao->kind == ANON_SOCKET){
			st->st_mode = S_IFSOCK | 0777;
		}else{
			st->st_mode = S_IFREG | 0600;
			st->st_size = (int64_t)AnonMemFdSize(current_task->files[fd].anon);
			st->st_blocks = (st->st_size + 511) / 512;
		}
		uint64_t now = rtc_get_epoch();
		st->st_atime = (int64_t)now;
		st->st_mtime = (int64_t)now;
		st->st_ctime = (int64_t)now;
		return 0;
	}
	return FsStatFile(&current_task->files[fd],st);
}

/*
 * int fstat(int fd, struct stat *buf)
 */
static long sys_newfstat(long fd, long buf, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	if(!buf)return -EFAULT;
	stat_t st;
	long r = stat_of_fd(fd, &st);
	if(r)return r;
	if(copy_to_user((void*)buf, &st, sizeof(st)))return -EFAULT;
	return 0;
}

/*
 * int statx(int dirfd, const char *path, int flags, unsigned mask, struct statx *buf)
 */
static long sys_statx(long dirfd, long path, long flags, long mask, long buf, long a6){
	(void)mask; (void)a6;
	if(!current_task || !current_task->mm)return -ENOSYS;
	if(!buf)return -EFAULT;
	stat_t st;
	uint32_t mnt_id = 0;
	//检查目标是否为fd自身
	_Bool self = false;
	if(!path){
		self = true;
	}else{
		char kpath[256];
		if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
		if(kpath[0] == '\0'){
			if(!(flags & AT_EMPTY_PATH))return -ENOENT;
			self = true;
		}
	}
	//如果为fd自身，直接获取fd的stat信息，否则解析dirfd+path
	if(self){
		long r = stat_of_fd(dirfd, &st);
		if(r)return r;
		if((int)dirfd >= 0 && (int)dirfd < MAX_FD && current_task->files[dirfd].mnt)
			mnt_id = current_task->files[dirfd].mnt->mnt_id;
	}else{
		char kpath[256];
		if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
		long r;
		if((int)dirfd != AT_FDCWD && kpath[0] != '/'){
			long lr = -ENOSYS;
			if(at_has_slash(kpath)){
				char full[512];
				lr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
				if(lr == 0)r = (flags & AT_SYMLINK_NOFOLLOW) ? FsLstat(full, &st) : FsStat(full, &st);
				else if(lr != -ENOSYS)return lr;
			}
			if(lr != 0){
				struct dentry *dir = FsDirOfFd((int)dirfd);
				if(!dir)return -ENOTDIR;
				r = FsStatAt(dir,kpath,&st);
			}
		}else if(flags & AT_SYMLINK_NOFOLLOW){
			r = FsLstat(kpath,&st);
		}else{
			r = FsStat(kpath,&st);
		}
		if(r)return r;
		FsStatMntId(kpath, &mnt_id);
	}
	//填充statx
	statx_t sx;
	memset(&sx, 0, sizeof(sx));
	sx.stx_mask = STATX_BASIC_STATS | STATX_MNT_ID;
	sx.stx_blksize = (uint32_t)st.st_blksize;
	sx.stx_nlink = (uint32_t)st.st_nlink;
	sx.stx_uid = (uint32_t)st.st_uid;
	sx.stx_gid = (uint32_t)st.st_gid;
	sx.stx_mode = (uint16_t)st.st_mode;
	sx.stx_ino = st.st_ino;
	sx.stx_size = (uint64_t)st.st_size;
	sx.stx_blocks = (uint64_t)st.st_blocks;
	sx.stx_atime.tv_sec  = st.st_atime;
	sx.stx_atime.tv_nsec = (uint32_t)st.st_atime_nsec;
	sx.stx_mtime.tv_sec  = st.st_mtime;
	sx.stx_mtime.tv_nsec = (uint32_t)st.st_mtime_nsec;
	sx.stx_ctime.tv_sec  = st.st_ctime;
	sx.stx_ctime.tv_nsec = (uint32_t)st.st_ctime_nsec;
	sx.stx_dev_major = (uint32_t)MAJOR((uint32_t)st.st_dev);
	sx.stx_dev_minor = (uint32_t)MINOR((uint32_t)st.st_dev);
	sx.stx_rdev_major = (uint32_t)MAJOR((uint32_t)st.st_rdev);
	sx.stx_rdev_minor = (uint32_t)MINOR((uint32_t)st.st_rdev);
	sx.stx_mnt_id = mnt_id;
	if(copy_to_user((void*)buf, &sx, sizeof(sx)))return -EFAULT;
	return 0;
}

/*
 * int access(const char *path, int mode)
 */
static long sys_access(long path, long mode, long a3, long a4, long a5, long a6){
	(void)mode; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOSYS;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	//R_OK/W_OK/X_OK换算成 MAY_*,F_OK(0)
	int mask = 0;
	if(mode & 4)mask |= MAY_READ;
	if(mode & 2)mask |= MAY_WRITE;
	if(mode & 1)mask |= MAY_EXEC;
	long ar = FsAccess(kpath, mask);
	return ar;
}

/*
 * int faccessat(int dirfd, const char *path, int mode, int flags)
 */
static long sys_faccessat(long dirfd, long path, long mode, long flags, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -EINVAL;
	char kpath[256];
	long pr = at_read_path_allow_empty(path, kpath, 256);
	if(pr)return pr;
	if(kpath[0] == 0){
		if(!(flags & AT_EMPTY_PATH))return -ENOENT;
		if(dirfd < 0 || dirfd >= MAX_FD || !current_task->files[dirfd].used)return -EBADF;
		return 0;
	}
	int mask = 0;
	if(mode & 4)mask |= MAY_READ;
	if(mode & 2)mask |= MAY_WRITE;
	if(mode & 1)mask |= MAY_EXEC;
	if((int)dirfd != AT_FDCWD && kpath[0] != '/'){
		if(at_has_slash(kpath)){
			char full[512];
			long fr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
			if(fr == 0)return FsAccess(full, mask);
			if(fr != -ENOSYS)return fr;
		}
		struct dentry *dir = FsDirOfFd((int)dirfd);
		if(!dir)return -ENOTDIR;
		return FsExistsAt(dir, kpath);
	}
	return FsAccess(kpath, mask);
}

/*
 * ssize_t readlink(const char *path, char *buf, size_t bufsiz)
 * 读取符号链接
 */
static long sys_readlink(long path, long buf, long bufsiz, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EINVAL;
	if(!path || !buf || bufsiz <= 0)return -EINVAL;
	if(bufsiz > 4096)bufsiz = 4096;//限制最大读取长度
	//复制路径到内核
	char kpath[256];
	if(strncpy_from_user(kpath,(void*)path,256) < 0)return -EFAULT;
	char kbuf[4096];
	long r = FsReadlink(kpath,kbuf,(int)bufsiz);//执行读取符号链接
	if(r < 0)return r;
	if(copy_to_user((void*)buf,kbuf,(uint64_t)r))return -EFAULT;//复制到用户空间
	return r;
}

/*
 * int link(const char *oldpath, const char *newpath)
 * 硬链接
 */
static long sys_link(long oldpath, long newpath, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	char kold[256], knew[256];
	if(strncpy_from_user(kold, (void*)oldpath, 256) < 0)return -EFAULT;//复制旧路径到内核
	if(strncpy_from_user(knew, (void*)newpath, 256) < 0)return -EFAULT;//复制新路径到内核
	return FsLink(kold, knew, 0);//执行硬链接操作
}

/*
 * int linkat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, int flags)
 * 硬链接
 */
static long sys_linkat(long olddirfd, long oldpath, long newdirfd, long newpath, long flags, long a6){
	(void)a6;
	if(!current_task)return -EPERM;
	char kold[256], knew[256];
	long pr = at_read_path(oldpath, kold, 256);
	if(pr)return pr;
	pr = at_read_path(newpath, knew, 256);
	if(pr)return pr;
	int follow = ((long)flags & AT_SYMLINK_FOLLOW) ? 1 : 0;
	struct dentry *odir = NULL,*ndir = NULL;
	char oname[MAX_NAME], nname[MAX_NAME];
	long r = at_split(olddirfd, kold, &odir, oname, MAX_NAME);
	if(r < 0 && r != -ENOSYS)return r;
	long r2 = at_split(newdirfd, knew, &ndir, nname, MAX_NAME);
	if(r2 < 0 && r2 != -ENOSYS)return r2;
	if(r == -ENOSYS || r2 == -ENOSYS){
		char ofull[512], nfull[512];
		const char *ouse = kold, *nuse = knew;
		if((int)olddirfd != AT_FDCWD && kold[0] != '/'){
			long fr = at_full_path(olddirfd, kold, ofull, (int)sizeof(ofull));
			if(fr == 0)ouse = ofull;
			else if(fr != -ENOSYS)return fr;
		}
		if((int)newdirfd != AT_FDCWD && knew[0] != '/'){
			long fr = at_full_path(newdirfd, knew, nfull, (int)sizeof(nfull));
			if(fr == 0)nuse = nfull;
			else if(fr != -ENOSYS)return fr;
		}
		return FsLink(ouse, nuse, follow);
	}
	return FsLinkAt(odir, oname, ndir, nname);
}

/*
 * int symlink(const char *target, const char *linkpath)
 */
static long sys_symlink(long target, long linkpath, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	if(!target || !linkpath)return -EFAULT;
	char ktarget[256], kpath[256];
	if(strncpy_from_user(ktarget,(void*)target,256) < 0)return -EFAULT;
	if(strncpy_from_user(kpath,(void*)linkpath,256) < 0)return -EFAULT;
	return FsSymlink(ktarget,kpath);
}

/*
 * int symlinkat(const char *target, int newdirfd, const char *linkpath)
 * 在newdirfd指定的目录下建符号链接
 */
static long sys_symlinkat(long target, long newdirfd, long linkpath, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	if(!target || !linkpath)return -EFAULT;
	char ktarget[256], kpath[256];
	if(strncpy_from_user(ktarget,(void*)target,256) < 0)return -EFAULT;
	if(strncpy_from_user(kpath,(void*)linkpath,256) < 0)return -EFAULT;
	//先从 fd 里取出目录, 取不到就按纯路径解析
	struct dentry *dir = NULL;
	char name[MAX_NAME];
	long r = at_split((int)newdirfd, kpath, &dir, name, MAX_NAME);
	if(r == -ENOSYS){
		if((int)newdirfd != AT_FDCWD && kpath[0] != '/'){
			char full[512];
			long fr = at_full_path(newdirfd, kpath, full, (int)sizeof(full));
			if(fr == 0)return FsSymlink(ktarget, full);
			if(fr != -ENOSYS)return fr;
		}
		return FsSymlink(ktarget,kpath);
	}
	if(r < 0)return r;
	return FsSymlinkAt(dir, name, ktarget);
}

/*
 * char *getcwd(char *buf, size_t size)
 * 成功返回字符串长度(含结尾NUL)
 */
static long sys_getcwd(long buf, long size, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EFAULT;
	if(!buf || size <= 0)return -EFAULT;
	char kbuf[512];
	int len = FsGetcwd(kbuf, sizeof(kbuf));
	if(len < 0)return len;
	if((uint64_t)len + 1 > (uint64_t)size)return -ERANGE;
	if(copy_to_user((void*)buf, kbuf, (uint64_t)len + 1))return -EFAULT;
	return (long)len + 1;//返回写入长度(含NUL)
}

/*
 * int chdir(const char *path)
 */
static long sys_chdir(long path, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOSYS;
	if(!path)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
	long cr = FsChdir(kpath);
	return cr;
}

/*
 * int chroot(const char *path)
 * 改变进程根目录
 */
static long sys_chroot(long path, long a2, long a3, long a4, long a5, long a6){
   (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
   if(!current_task || !current_task->mm)return -ENOSYS;
   if(!path)return -EFAULT;
   if(!CredIsRoot(CurrentCred()))return -EPERM;
   char kpath[256];
   if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
   return FsChroot(kpath);
}

/*
 * int fchdir(int fd)
 * 按已打开的目录fd切换工作目录(O_PATH打开的目录fd同样可用)
 */
static long sys_fchdir(long fd, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOSYS;
	if(fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	return FsFchdir(&current_task->files[fd]);
}
/*DeepSeek V4 Flash-END*/
/*DeepSeek V4 Pro*/
/*
 * int ioctl(int fd, unsigned long request, ...)
 * 控制台fd支持终端相关请求(termios/窗口/前台组); 其余一律-ENOTTY
 */
static long sys_ioctl(long fd, long request, long arg, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOTTY;
	if(fd < 0 || fd >= MAX_FD)return -ENOTTY;
	//块设备ioctl
	if(current_task->files[fd].used && current_task->files[fd].inode &&
	   (current_task->files[fd].inode->i_mode & S_IFMT) == S_IFBLK){
		uint32_t rmaj = MAJOR((uint32_t)current_task->files[fd].inode->i_rdev);
		uint32_t rmin = MINOR((uint32_t)current_task->files[fd].inode->i_rdev);
		bdev_t *bd = NULL;
		for(int i = 0;i < BlkBdevCount();i ++){
			bdev_t *b = BlkBdevAt(i);
			if(b && b->bd_major == rmaj && b->bd_minor == rmin){ bd = b; break; }
		}
		if(bd){
			switch((unsigned long)request){
			case 0x80081272:{//BLKGETSIZE64
				uint64_t sz = bd->bd_nr_sectors * 512ULL;
				if(copy_to_user((void*)arg, &sz, sizeof(sz)))return -EFAULT;
				return 0;
			}
			case 0x1260:{//BLKGETSIZE
				uint32_t sz = (uint32_t)(bd->bd_nr_sectors & 0xffffffffu);
				if(copy_to_user((void*)arg, &sz, sizeof(sz)))return -EFAULT;
				return 0;
			}
			case 0x1268:{//BLKSSZGET
				uint32_t s = bd->bd_block_size ? bd->bd_block_size : 512;
				if(copy_to_user((void*)arg, &s, sizeof(s)))return -EFAULT;
				return 0;
			}
			case 0x127B:{//BLKPBSZGET
				uint32_t s = 512;
				if(copy_to_user((void*)arg, &s, sizeof(s)))return -EFAULT;
				return 0;
			}
			default:return -ENOTTY;
			}
		}
	}
	//仅控制台fd: 已打开的虚拟控制台 或 未使用的0/1/2
	if(!fd_is_console(fd) && !(fd < 3 && !current_task->files[fd].used))return -ENOTTY;
	switch((unsigned long)request){
	case TTY_TCGETS:{//老式termios
		tty_termios_legacy_t t;
		TTY_TermExportLegacy(&t);
		current_task->files[fd].tty_mark = true;//查询过终端: 之后read走行规程
		if(copy_to_user((void*)arg, &t, sizeof(t)))return -EFAULT;
		return 0;
	}
	case TTY_TCGETS2:{//struct termios2(glibc isatty走这里)
		tty_termios2_t t;
		TTY_TermExport2(&t);
		current_task->files[fd].tty_mark = true;
		if(copy_to_user((void*)arg, &t, sizeof(t)))return -EFAULT;
		return 0;
	}
	case TTY_TCSETS: case TTY_TCSETSW: case TTY_TCSETSF:{
		tty_termios_legacy_t t;
		if(copy_from_user(&t, (void*)arg, sizeof(t)))return -EFAULT;
		TTY_TermImportLegacy(&t);
		current_task->files[fd].tty_mark = true;
		return 0;
	}
	case TTY_TCSETS2: case TTY_TCSETSW2: case TTY_TCSETSF2:{
		tty_termios2_t t;
		if(copy_from_user(&t, (void*)arg, sizeof(t)))return -EFAULT;
		TTY_TermImport2(&t);
		current_task->files[fd].tty_mark = true;
		return 0;
	}
	case TTY_TIOCGPGRP:{//前台进程组: 无进程组概念, 返回自身pid(与getpgid自洽)
		int32_t pgrp = (int32_t)current_task->pid;
		if(copy_to_user((void*)arg, &pgrp, sizeof(pgrp)))return -EFAULT;
		return 0;
	}
	case TTY_TIOCSPGRP:return 0;//作业控制设置: 接受并忽略(假装成功)
	case 0x540E:return 0;        //TIOCSCTTY: agetty/login 设控制终端
	case 0x5422:return 0;        //TIOCNOTTY: 释放控制终端
	case 0x5517:return 0;        //TIOCVHANGUP
	case 0x540B:return 0;        //TCFLSH: 冲洗输入输出
	case 0x540C:return 0;        //TCSBRK
	case 0x5409:return 0;        //TCXONC
	case 0x5429:{                //TIOCGSID: 会话号, 无会话概念时给自身pid
		int32_t sid = (int32_t)current_task->pid;
		if(copy_to_user((void*)arg, &sid, sizeof(sid)))return -EFAULT;
		return 0;
	}
	case 0x4B44:{                //KDGKBMODE: 报告 K_XLATE
		int32_t m = 0;
		if(copy_to_user((void*)arg, &m, sizeof(m)))return -EFAULT;
		return 0;
	}
	case 0x4B45:return 0;        //KDSKBMODE: 接受并忽略
	case 0x5606:case 0x5607:return 0;//VT_ACTIVATE / VT_WAITACTIVE
	case 0x5608:TTY_ResetScreen();return 0;//VT_DISALLOCATE: 清屏并复位光标
	case TTY_TIOCGWINSZ:{
		struct tty_winsize ws;
		TTY_GetWinsize(&ws);
		if(copy_to_user((void*)arg, &ws, sizeof(ws)))return -EFAULT;
		return 0;
	}
	case TTY_FIONREAD:{
		int32_t zero = 0;
		if(copy_to_user((void*)arg, &zero, sizeof(zero)))return -EFAULT;
		return 0;
	}
	default:return -ENOTTY;
	}
}

/*
 * pid_t getpgid(pid_t pid) / pid_t getpgrp(void) / int setpgid(pid_t pid, pid_t pgid)
 * 无进程组概念: 查询一律返回自身pid(与TIOCGPGRP自洽, 避免shell作业控制初始化时死循环);
 * 设置假装成功
 */
static long sys_getpgid(long pid, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ESRCH;
	if(pid == 0 || pid == (long)current_task->pid)return (long)current_task->pid;
	task_struct *t = TaskFind((pid_t)pid);
	if(!t)return -ESRCH;
	return (long)t->pid;
}

static long sys_getpgrp(long a1, long a2, long a3, long a4, long a5, long a6){
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return 0;
	return (long)current_task->pid;
}

static long sys_setpgid(long pid, long pgid, long a3, long a4, long a5, long a6){
	(void)pid; (void)pgid; (void)a3; (void)a4; (void)a5; (void)a6;
	return 0;//无进程组: 假装成功(让shell的作业控制初始化通过)
}

/*
 * pid_t setsid(void)
 * 创建新绘画
 */
static long sys_setsid(long a1, long a2, long a3, long a4, long a5, long a6){
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return (long)current_task->pid;
}

/*
 * pid_t getsid(pid_t pid)
 * 返回会话ID
 */
static long sys_getsid(long pid, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ESRCH;
	if(pid == 0 || pid == (long)current_task->pid)return (long)current_task->pid;
	task_struct *t = TaskFind((pid_t)pid);
	if(!t)return -ESRCH;
	return (long)t->pid;
}

//把内核缓冲区里的数据写入已打开的描述符(管道或文件/设备),返回写入字节数
static long fd_write_kbuf(long fd, const char *kbuf, long len){
	if(current_task->files[fd].anon)return (long)AnonWrite(current_task->files[fd].anon,kbuf,len);
	if(current_task->files[fd].pipe){
		long pw = pipeWrite((struct pipe*)current_task->files[fd].pipe, kbuf, (uint64_t)len, (current_task->files[fd].flags & O_NONBLOCK) ? 1 : 0);
		if(pw == -EPIPE)SignalSend(current_task, SIGPIPE, SI_KERNEL, 0, 0);
		if(pw <= 0)return pw < 0 ? pw : -ENOSPC;
		return pw;
	}
	uint64_t n = FsWrite(&current_task->files[fd], kbuf, (uint64_t)len);
	if(n == 0)return -ENOSPC;
	return (long)n;
}

/*
 * ssize_t writev(int fd, const struct iovec *iov, int iovcnt)
 * 聚合写(TTY输出或文件写入), 返回写入总字节数
 */
static long sys_writev(long fd, long iov, long iovcnt, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(iovcnt < 0 || iovcnt > 1024)return -EMSGSIZE;
	if(iovcnt == 0)return 0;
	if(!iov)return -EFAULT;
	char kbuf[512];
	long total = 0;
	uint64_t used = 0;
	long base_idx = 0;
	_Bool tty_out = ((fd == 1 || fd == 2) && (!current_task || !current_task->files[fd].used)) || (fd_is_console(fd) && (current_task->files[fd].flags & O_ACCMODE) != O_RDONLY);
	if(!tty_out){
		if(!current_task)return -EBADF;
		if(fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
		if((current_task->files[fd].flags & O_ACCMODE) == O_RDONLY)return -EBADF;
	}
	while(base_idx < iovcnt){
		long n = iovcnt - base_idx;
		if(n > 32)n = 32;
		struct iovec vec[32];
		if(copy_from_user(vec, (void*)((uintptr_t)iov + (uint64_t)base_idx * sizeof(struct iovec)), (uint64_t)n * sizeof(struct iovec)))return total ? total : -EFAULT;
		for(int i = 0; i < n; i++){
			uint64_t len = vec[i].iov_len;
			if(!len)continue;
			uintptr_t base = (uintptr_t)vec[i].iov_base;
			if(base >= USER_VADDR_MAX || len > (uint64_t)(USER_VADDR_MAX - base))return total ? total : -EFAULT;
			uint64_t done = 0;
			while(done < len){
				uint64_t chunk = len - done;
				uint64_t room = sizeof(kbuf) - used;
				if(chunk > room)chunk = room;
				if(copy_from_user(kbuf + used, (const char*)base + done, chunk))return total ? total : -EFAULT;
				used += chunk;
				done += chunk;
				//缓冲区写满,整块下发
				if(used == sizeof(kbuf)){
					if(tty_out){
						for(uint64_t j = 0; j < used; j++)TTY_PrintChar(kbuf[j], CurrentConsoleStyle.TextColor);
						total += (long)used;
					}else{
						long w = fd_write_kbuf(fd, kbuf, (long)used);
						if(w <= 0)return total ? total : w;
						total += w;
						if((uint64_t)w < used)return total;//部分写出,未发部分由调用方重发
					}
					used = 0;
				}
			}
		}
		base_idx += n;
	}
	//把剩下的部分一次下发
	if(used){
		if(tty_out){
			for(uint64_t j = 0; j < used; j++)TTY_PrintChar(kbuf[j], CurrentConsoleStyle.TextColor);
			total += (long)used;
		}else{
			long w = fd_write_kbuf(fd, kbuf, (long)used);
			if(w <= 0)return total ? total : w;
			total += w;
			if((uint64_t)w < used)return total;//部分写出,未发部分由调用方重发
		}
	}
	return total;
}

/*
 * ssize_t readv(int fd, const struct iovec *iov, int iovcnt)
 */
static long sys_readv(long fd, long iov, long iovcnt, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	//检查参数
	if((iovcnt < 0) || (iovcnt > 1024))return -EMSGSIZE;
	if(iovcnt == 0)return 0;
	if(!iov)return -EFAULT;
	//遍历iov、并读到缓冲区
	long total = 0;
	long base_idx = 0;
	while(base_idx < iovcnt){
		//每次最多处理32个iov
		long n = iovcnt - base_idx;
		if(n > 32)n = 32;
		struct iovec vec[32];
		if(copy_from_user(vec, (void*)((uintptr_t)iov + (uint64_t)base_idx * sizeof(struct iovec)), (uint64_t)n * sizeof(struct iovec)))return total ? total : -EFAULT;//复制用户空间的iovec到内核
		//逐个处理
		for(int i = 0; i < n; i++){
			//长度
			uint64_t len = vec[i].iov_len;
			if(!len)continue;
			//缓冲区
			uintptr_t base = (uintptr_t)vec[i].iov_base;
			if(base >= USER_VADDR_MAX)return total ? total : -EFAULT;
			while(len > 0){
				uint64_t chunk = len;
				if(chunk > (uint64_t)(USER_VADDR_MAX - base))chunk = (uint64_t)(USER_VADDR_MAX - base);
				if(!chunk)return total ? total : -EFAULT;
				long r = sys_read(fd, (long)base, (long)chunk, 0, 0, 0);
				if(r < 0)return total ? total : r;
				if(r == 0)return total;
				total += r;
				base += (uintptr_t)r;
				len -= (uint64_t)r;
				if((uint64_t)r < chunk)return total;
				if((PollFdReady(fd, FSPOLL_IN) & FSPOLL_IN) == 0)return total;
			}
		}
		base_idx += n;
	}
	return total;
}

/*
 * int utimensat(int dirfd, const char *path, const struct timespec times[2], int flags)
 * times==NULL: atime/mtime 都设为当前; tv_nsec==UTIME_NOW 设为当前, UTIME_OMIT 保持原值
 * 无符号链接, AT_SYMLINK_NOFOLLOW 忽略; path 为 NULL/空且带 AT_EMPTY_PATH 时作用于 dirfd 自身
 * (glibc 的 futimens(fd,times) 就是 utimensat(fd, NULL, times, 0))
 */
static long sys_utimensat(long dirfd, long path, long times, long flags, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOSYS;
	int64_t now = (int64_t)rtc_get_epoch();
	int64_t at = now, mt = now;
	if(times){
		timespec_t ts[2];
		if(copy_from_user(ts, (void*)times, sizeof(ts)))return -EFAULT;
		for(int i = 0; i < 2; i ++){
			if(ts[i].tv_nsec == UTIME_OMIT){
				if(i == 0)at = -1; else mt = -1;
				continue;
			}
			if(ts[i].tv_nsec == UTIME_NOW)continue;
			if(ts[i].tv_nsec < 0 || ts[i].tv_nsec >= 1000000000L || ts[i].tv_sec < 0)return -EINVAL;
			if(i == 0)at = (int64_t)ts[i].tv_sec; else mt = (int64_t)ts[i].tv_sec;
		}
	}
	//path 为 NULL 或空串: 作用于 fd 自身(glibc 的 futimens 走这里)
	_Bool self = false;
	char kpath[256];
	if(!path){
		self = true;
	}else{
		if(strncpy_from_user(kpath, (void*)path, 256) < 0)return -EFAULT;
		if(kpath[0] == '\0'){
			if(!(flags & AT_EMPTY_PATH))return -ENOENT;
			self = true;
		}
	}
	if(self){
		if(dirfd < 0 || dirfd >= MAX_FD || !current_task->files[dirfd].used)return -EBADF;
		return FsUtimeFd(&current_task->files[dirfd], at, mt, now);
	}
	//dirfd + 相对名
	if((int)dirfd != AT_FDCWD && kpath[0] != '/'){
		if(at_has_slash(kpath)){
			char full[512];
			long fr = at_full_path(dirfd, kpath, full, (int)sizeof(full));
			if(fr == 0)return FsUtime(full, at, mt, now);
			if(fr != -ENOSYS)return fr;
		}
		struct dentry *dir = FsDirOfFd((int)dirfd);
		if(!dir)return -ENOTDIR;
		return FsUtimeAt(dir, kpath, at, mt, now);
	}
	return FsUtime(kpath, at, mt, now);
}

/*
 * int set_robust_list(struct robust_list_head *head, size_t len)
 * 单核内核无健壮互斥需求, 忽略指针返回0
 */
static long sys_set_robust_list(long head, long len, long a3, long a4, long a5, long a6){
	(void)head; (void)len; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOSYS;
	return 0;
}

static rlimit64_t g_rlim[RLIMIT_NLIMITS];
static _Bool g_rlim_ready = false;

//填充默认限制
static void rlim_init(void){
	if(g_rlim_ready)return;
	g_rlim_ready = true;
	for(int i = 0;i < RLIMIT_NLIMITS;i ++){
		g_rlim[i].rlim_cur = RLIM_INFINITY;
		g_rlim[i].rlim_max = RLIM_INFINITY;
	}
	g_rlim[RLIMIT_CORE].rlim_cur     = 0;//默认不产生 core
	g_rlim[RLIMIT_NOFILE].rlim_cur   = MAX_FD;
	g_rlim[RLIMIT_NOFILE].rlim_max   = MAX_FD;
	g_rlim[RLIMIT_STACK].rlim_cur    = 8ULL * 1024 * 1024;
	g_rlim[RLIMIT_MEMLOCK].rlim_cur  = 8ULL * 1024 * 1024;
	g_rlim[RLIMIT_MEMLOCK].rlim_max  = 8ULL * 1024 * 1024;
	g_rlim[RLIMIT_NPROC].rlim_cur    = 4096;
	g_rlim[RLIMIT_NPROC].rlim_max    = 4096;
}

//查询一项资源限制
void RlimitGet(int resource, uint64_t *cur, uint64_t *max){
	rlim_init();
	if(resource < 0 || resource >= RLIMIT_NLIMITS)resource = 0;
	if(cur)*cur = g_rlim[resource].rlim_cur;
	if(max)*max = g_rlim[resource].rlim_max;
}

//设置一项资源限制
static int rlim_set(int resource, uint64_t cur, uint64_t max){
	rlim_init();
	if(resource < 0 || resource >= RLIMIT_NLIMITS)return -EINVAL;
	if(cur > max)return -EINVAL;
	//fd上限受MAX_FD限制
	if(resource == RLIMIT_NOFILE){
		if(cur > MAX_FD)cur = MAX_FD;
		if(max > MAX_FD)max = MAX_FD;
	}
	g_rlim[resource].rlim_cur = cur;
	g_rlim[resource].rlim_max = max;
	return 0;
}

/*
 * int getrlimit(int resource, struct rlimit *rlim)
 */
static long sys_getrlimit(long resource, long rlim, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!rlim)return -EFAULT;
	rlimit64_t rl;
	RlimitGet((int)resource, &rl.rlim_cur, &rl.rlim_max);
	if(copy_to_user((void*)rlim, &rl, sizeof(rl)))return -EFAULT;
	return 0;
}

/*
 * int setrlimit(int resource, const struct rlimit *rlim)
 */
static long sys_setrlimit(long resource, long rlim, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!rlim)return -EFAULT;
	rlimit64_t rl;
	if(copy_from_user(&rl, (void*)rlim, sizeof(rl)))return -EFAULT;
	return rlim_set((int)resource, rl.rlim_cur, rl.rlim_max);
}

/*
 * int prlimit64(pid_t pid, int resource, const struct rlimit64 *new, struct rlimit64 *old)
 * 
 */
static long sys_prlimit64(long pid, long resource, long newlim, long oldlim, long a5, long a6){
	(void)a5; (void)a6;
	if(pid != 0)return -EINVAL;//只支持当前进程
	if((int)resource < 0 || (int)resource >= RLIMIT_NLIMITS)return -EINVAL;
	rlimit64_t old;
	RlimitGet((int)resource, &old.rlim_cur, &old.rlim_max);
	if(newlim){
		rlimit64_t nl;
		if(copy_from_user(&nl, (void*)newlim, sizeof(nl)))return -EFAULT;
		int r = rlim_set((int)resource, nl.rlim_cur, nl.rlim_max);
		if(r < 0)return r;
	}
	if(oldlim && copy_to_user((void*)oldlim, &old, sizeof(old)))return -EFAULT;
	return 0;
}

/*
 * int getpriority(int which, int who)
 */
static long sys_getpriority(long which, long who, long a3, long a4, long a5, long a6){
	(void)which; (void)who; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ESRCH;
	return 0;
}

/*
 * int setpriority(int which, int who, int prio)
 */
static long sys_setpriority(long which, long who, long prio, long a4, long a5, long a6){
	(void)which; (void)who; (void)prio; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ESRCH;
	return 0;
}

//伪随机数状态(xorshift64, 种子来自TSC)
static uint64_t g_rng_state = 0;

/*
 * ssize_t getrandom(void *buf, size_t len, unsigned flags)
 * 伪随机填充(GRND_NONBLOCK等标志忽略), 返回写入字节数
 */
static long sys_getrandom(long buf, long len, long flags, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(flags & ~(long)(0x1 | 0x2 | 0x4))return -EINVAL;
	if(len < 0)return -EINVAL;
	if(!buf && len > 0)return -EFAULT;
	if(len == 0)return 0;
	if(!g_rng_state)g_rng_state = rdtsc() | 1;
	uint8_t kbuf[128];
	long total = 0;
	while(total < len){
		long chunk = len - total;
		if(chunk > (long)sizeof(kbuf))chunk = sizeof(kbuf);
		for(long i = 0; i < chunk; i++){
			g_rng_state ^= g_rng_state << 13;
			g_rng_state ^= g_rng_state >> 7;
			g_rng_state ^= g_rng_state << 17;
			kbuf[i] = (uint8_t)g_rng_state;
		}
		if(copy_to_user((char*)buf + total, kbuf, (uint64_t)chunk))return total ? total : -EFAULT;
		total += chunk;
	}
	return total;
}

/*
 * ssize_t readlinkat(int dirfd, const char *path, char *buf, size_t bufsiz)
 * 读符号链接目标
 */
static long sys_readlinkat(long dirfd, long path, long buf, long bufsiz, long a5, long a6){
	(void)a5; (void)a6;
	if(!current_task)return -EINVAL;
	if(!path || !buf || bufsiz <= 0)return -EINVAL;
	if(bufsiz > 4096)bufsiz = 4096;//限制最大读取长度
	char kpath[256];
	long pr = at_read_path_allow_empty(path, kpath, 256);
	if(pr)return pr;
	if(kpath[0] == 0){
		if(dirfd < 0 || dirfd >= MAX_FD || !current_task->files[dirfd].used)return -EBADF;
		fs_file_t *ff = &current_task->files[dirfd];
		struct inode *ino = ff->inode;
		if(!ino || (ino->i_mode & S_IFMT) != S_IFLNK)return -EINVAL;
		if(!ino->i_op || !ino->i_op->get_link)return -EINVAL;
		const char *target = NULL;
		long lr = ino->i_op->get_link(ff->dentry, ino, &target);
		if(lr < 0)return lr;
		if(!target)return -EINVAL;
		char tbuf[4096];
		int tl = (int)strlen(target);
		if(tl >= (int)bufsiz)tl = (int)bufsiz - 1;
		memcpy(tbuf, target, (size_t)tl);
		if(copy_to_user((void*)buf, tbuf, (uint64_t)tl))return -EFAULT;
		return tl;
	}
	//把fd+相对名拼成绝对路径
	char full[512];
	const char *use = kpath;
	long r = at_full_path((int)dirfd, kpath, full, sizeof(full));
	if(r == 0)use = full;
	else if(r != -ENOSYS)return r;
	char kbuf[4096];
	r = FsReadlink(use, kbuf, (int)bufsiz);
	if(r < 0)return r;
	if(copy_to_user((void*)buf, kbuf, (uint64_t)r))return -EFAULT;//复制到用户空间
	return r;
}

/*
 * int gettimeofday(struct timeval *tv, void *tz)
 * tz忽略; tv可为NULL(仅查询成功)
 */
static long sys_gettimeofday(long tv, long tz, long a3, long a4, long a5, long a6){
	(void)tz; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!tv)return 0;
	timeval_t t;
	t.tv_sec = (long)rtc_get_epoch();
	t.tv_usec = (long)((SYSTEM_TimerTicks * 10000) % 1000000);//tick=10ms
	if(copy_to_user((void*)tv, &t, sizeof(t)))return -EFAULT;
	return 0;
}

/*
 * time_t time(time_t *tloc)
 * 返回当前UTC时间戳, tloc非NULL时同时写入
 */
static long sys_time(long tloc, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	uint64_t e = rtc_get_epoch();
	if(tloc && copy_to_user((void*)tloc, &e, sizeof(e)))return -EFAULT;
	return (long)e;
}

/*
 * int clock_gettime(clockid_t clk_id, struct timespec *tp)
 * 支持实时钟、单调钟、BOOTTIME、RAW与CPU时钟
 */
//时钟归类: 0=实时钟 1=单调钟 -1=不支持
static int clock_kind(long clk){
	switch(clk){
		case CLOCK_REALTIME:
		case CLOCK_REALTIME_COARSE:
		case CLOCK_TAI:
			return 0;
		case CLOCK_MONOTONIC:
		case CLOCK_MONOTONIC_COARSE:
		case CLOCK_MONOTONIC_RAW:
		case CLOCK_BOOTTIME:
		case CLOCK_PROCESS_CPUTIME_ID:
		case CLOCK_THREAD_CPUTIME_ID:
			return 1;
		default:
			return -1;
	}
}

static long sys_clock_gettime(long clk, long tp, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!tp)return -EFAULT;
	timespec_t ts;
	int kind = clock_kind(clk);
	if(kind < 0)return -EINVAL;
	if(kind == 0){
		ts.tv_sec = (long)rtc_get_epoch();
		ts.tv_nsec = (long)((SYSTEM_TimerTicks * 10000) % 1000000) * 1000L;
	}else{
		uint64_t ms = SYSTEM_TimerTicks * 10;//每tick 10ms
		ts.tv_sec = (long)(ms / 1000);
		ts.tv_nsec = (long)(ms % 1000) * 1000000L;
	}
	if(copy_to_user((void*)tp, &ts, sizeof(ts)))return -EFAULT;
	return 0;
}

/*
 * int clock_getres(clockid_t clk_id, struct timespec *res)
 * 分辨率=10ms(OS_TICK_HZ=100)
 */
static long sys_clock_getres(long clk, long tp, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(clock_kind(clk) < 0)return -EINVAL;
	if(tp){
		timespec_t ts = {0, 10000000L};//10ms
		if(copy_to_user((void*)tp, &ts, sizeof(ts)))return -EFAULT;
	}
	return 0;
}

/*
 * int clock_nanosleep(clockid_t clk, int flags, const struct timespec *req, struct timespec *rem)
 * sleep()/nanosleep 最终走这里(glibc)
 */
static long sys_clock_nanosleep(long clk, long flags, long req, long rem, long a5, long a6){
	(void)a5; (void)a6;
	if(!req)return -EFAULT;
	timespec_t ts;
	if(copy_from_user(&ts, (void*)req, sizeof(ts)))return -EFAULT;
	if(ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000L)return -EINVAL;
	int kind = clock_kind(clk);
	if(kind < 0)return -EINVAL;
	uint64_t ms;
	if(!(flags & 1)){
		//相对时间
		ms = (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
	}else{
		//绝对时间(TIMER_ABSTIME): 相对当前时钟求差值
		uint64_t cur_sec, cur_nsec;
		if(kind == 1){
			uint64_t m = SYSTEM_TimerTicks * 10;
			cur_sec = m / 1000;
			cur_nsec = (m % 1000) * 1000000L;
		}else{
			cur_sec = rtc_get_epoch();
			cur_nsec = ((SYSTEM_TimerTicks * 10000) % 1000000) * 1000L;
		}
		int64_t delta = ((int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec)
		              - ((int64_t)cur_sec * 1000000000LL + (int64_t)cur_nsec);
		if(delta <= 0)return 0;
		ms = (uint64_t)delta / 1000000;
	}
	uint64_t t0 = SYSTEM_TimerTicks;
	msleep(ms);
	if(SignalPending()){
		uint64_t elapsed = (SYSTEM_TimerTicks - t0) * 10;
		uint64_t remain = (elapsed < ms) ? (ms - elapsed) : 0;
		if(rem && !(flags & 1)){
			timespec_t rt;
			rt.tv_sec = (long)(remain / 1000);
			rt.tv_nsec = (long)((remain % 1000) * 1000000L);
			if(copy_to_user((void*)rem, &rt, sizeof(rt)))return -EFAULT;
		}
		return -EINTR;
	}
	if(rem){
		timespec_t zero = {0, 0};
		if(copy_to_user((void*)rem, &zero, sizeof(zero)))return -EFAULT;
	}
	return 0;
}

/*
 * int fcntl(int fd, int cmd, ...)
 * 仅支持 F_GETFD/F_GETFL/F_SETFL, 其余-EINVAL
 * 关键: fd 0/1/2 永远"有效"(F_GETFD返回0), 否则glibc会误判标准输出未打开而丢弃输出
 */
static long sys_fcntl(long fd, long cmd, long arg, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	if(fd < 0 || fd >= MAX_FD)return -EBADF;
	_Bool real = current_task->files[fd].used;//是否为真实表项(文件/管道/已重定向或复制的标准fd)
	if(!real && fd >= 3)return -EBADF;
	switch(cmd){
	case F_DUPFD://0: 复制到最小空闲fd(>=arg)
	case F_DUPFD_CLOEXEC://1030
	{
		long minfd = arg;
		if(minfd < 3)minfd = 3;
		for(long i = minfd; i < MAX_FD; i++){
			if(!current_task->files[i].used){
				long r = fd_dup_to(fd, i);
				if(r >= 0 && cmd == F_DUPFD_CLOEXEC)current_task->files[i].flags |= O_CLOEXEC;
				return r;
			}
		}
		return -EINVAL;
	}
	case F_GETFD://1
		return (current_task->files[fd].flags & O_CLOEXEC) ? 1 : 0;
	case F_SETFD://2
		if(!real)return 0;
		if(arg & 1)current_task->files[fd].flags |= O_CLOEXEC;//FD_CLOEXEC
		else current_task->files[fd].flags &= ~O_CLOEXEC;
		return 0;
	case F_GETFL://3
		if(!real)return O_RDWR;
		return current_task->files[fd].flags & ~O_CLOEXEC;//O_CLOEXEC不属于文件状态标志
	case F_SETFL://4
		if(!real)return 0;
		current_task->files[fd].flags = (current_task->files[fd].flags & ~(O_APPEND | O_NONBLOCK)) | ((int)arg & (O_APPEND | O_NONBLOCK));
		return 0;
	case F_GETLK://5
	{
		if(!arg)return -EINVAL;
		uint16_t unlck = F_UNLCK;
		if(copy_to_user((void*)arg, &unlck, 2))return -EFAULT;
		return 0;
	}
	case F_SETLK://6
	case F_SETLKW://7
		return 0;
	case 37://F_OFD_SETLK
	case 38://F_OFD_SETLKW
		return 0;
	case F_SETOWN://8
		return 0;
	case F_GETOWN://9
		return 0;
	case F_SETPIPE_SZ://1031
		return (long)arg;
	case F_GETPIPE_SZ://1032
		return 65536;
	case F_ADD_SEALS://1033
	{
		if(!real)return -EBADF;
		fs_file_t *af = &current_task->files[fd];
		if(!af->anon || ((anon_obj_t*)af->anon)->kind != ANON_MEMFD)return -EINVAL;
		return AnonMemFdSetSeals(af->anon, (uint32_t)arg);
	}
	case F_GET_SEALS://1034
	{
		if(!real)return -EBADF;
		fs_file_t *af = &current_task->files[fd];
		if(!af->anon || ((anon_obj_t*)af->anon)->kind != ANON_MEMFD)return -EINVAL;
		return (long)AnonMemFdGetSeals(af->anon);
	}
	default:
		return -EINVAL;
	}
}

/*
 * int poll(struct pollfd *fds, nfds_t nfds, int timeout)
 */
#define KPOLL_IN   0x001
#define KPOLL_OUT  0x004
#define KPOLL_ERR  0x008
#define KPOLL_HUP  0x010
#define KPOLL_NVAL 0x020
#define KPOLL_MAX  64

typedef struct { int fd; short events; short revents; } kpollfd_t;

static long sys_poll(long fds, long nfds, long timeout, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(nfds < 0)return -EINVAL;
	if(nfds == 0){//没有要查的fd: 纯粹当延时用
		if(timeout > 0)msleep((uint64_t)timeout);
		return 0;
	}
	if(!fds)return -EFAULT;
	uint64_t start = SYSTEM_TimerTicks;
	for(;;){
		long ready = 0;
		//分批扫描用户pollfd数组
		for(long base = 0; base < nfds; base += KPOLL_MAX){
			long cnt = nfds - base;
			if(cnt > KPOLL_MAX)cnt = KPOLL_MAX;
			kpollfd_t pfd[KPOLL_MAX];
			unsigned long bytes = (unsigned long)cnt * sizeof(kpollfd_t);
			uintptr_t ub = (uintptr_t)fds + (uintptr_t)base * sizeof(kpollfd_t);
			if(copy_from_user(pfd, (void*)ub, bytes))return -EFAULT;
			long br = 0;
			for(long i = 0; i < cnt; i++){
				short ev = pfd[i].events;
				short rv = 0;
				if(pfd[i].fd >= 0)rv = PollFdReady(pfd[i].fd,ev);
				rv &= (short)(ev | KPOLL_NVAL | KPOLL_ERR | KPOLL_HUP);//ERR/HUP/NVAL 总是上报
				pfd[i].revents = rv;
				if(rv)br++;
			}
			if(copy_to_user((void*)ub, pfd, bytes))return -EFAULT;
			ready += br;
		}
		if(ready > 0)return ready;
		int64_t left = -1;
		if(timeout >= 0){
			uint64_t elapsed = (SYSTEM_TimerTicks - start) * 10;
			if(elapsed >= (uint64_t)timeout)return 0;
			left = (int64_t)((uint64_t)timeout - elapsed);
		}
		int w = PollWait(left);
		if(w == POLL_WAIT_TIMEOUT)return 0;
		if(w == POLL_WAIT_INTR)return -EINTR;
	}
}

/*
 * int ppoll(struct pollfd *fds, nfds_t nfds, const struct timespec *tmo, const sigset_t *mask, size_t sz)
 */
static long sys_ppoll(long fds, long nfds, long tsp, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	long timeout = -1;
	if(tsp){
		struct { long sec; long nsec; } ts;
		if(copy_from_user(&ts, (void*)tsp, sizeof(ts)))return -EFAULT;
		if(ts.sec < 0 || ts.nsec < 0)return -EINVAL;
		timeout = ts.sec * 1000 + ts.nsec / 1000000;
		if(ts.nsec % 1000000)timeout ++;
	}
	return sys_poll(fds, nfds, timeout, 0, 0, 0);
}

#define KEP_BATCH 64//栈上分批处理的批大小

typedef struct __attribute__((packed)) kepoll_event_user {
	uint32_t events;
	uint64_t data;
} kepoll_event_user_t;

//int epoll_create1(int flags)
static long sys_epoll_create1(long flags, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	if(flags & ~(long)O_CLOEXEC)return -EINVAL;
	int fd = EpollCreate();
	if(fd >= 0 && (flags & O_CLOEXEC))current_task->files[fd].flags |= O_CLOEXEC;
	return fd;
}

//int epoll_ctl(int epfd, int op, int fd, struct epoll_event *event)
static long sys_epoll_ctl(long epfd, long op, long fd, long event, long a5, long a6){
	(void)a5; (void)a6;
	uint32_t events = 0;
	uint64_t data   = 0;
	if(op != EP_CTL_DEL){
		if(!event)return -EFAULT;
		kepoll_event_user_t ev;
		if(copy_from_user(&ev, (void*)event, sizeof(ev)))return -EFAULT;
		events = ev.events;
		data   = ev.data;
	}
	return EpollCtl((int)epfd, (int)op, fd, events, data);
}

//int epoll_wait(int epfd, struct epoll_event *events, int maxevents, int timeout)
static long sys_epoll_wait_common(long epfd, long events, long maxevents, long timeout, _Bool have_mask){
	(void)have_mask;
	if(maxevents <= 0)return -EINVAL;
	if(!events)return -EFAULT;
	kepoll_event_t out[KEP_BATCH];
	int want = (maxevents > KEP_BATCH) ? KEP_BATCH : (int)maxevents;
	int n = EpollWait((int)epfd, out, want, (int64_t)timeout);
	if(n <= 0)return n;
	if(copy_to_user((void*)events, out, (unsigned long)n * sizeof(kepoll_event_t)))return -EFAULT;
	return n;
}

//int epoll_pwait(int epfd, ... , const sigset_t *sigmask, size_t sigsetsize)
static long sys_epoll_wait(long epfd, long events, long maxevents, long timeout, long a5, long a6){
	(void)a5; (void)a6;
	return sys_epoll_wait_common(epfd, events, maxevents, timeout, false);
}

static long sys_epoll_pwait(long epfd, long events, long maxevents, long timeout, long a5, long a6){
	(void)a5; (void)a6;
	return sys_epoll_wait_common(epfd, events, maxevents, timeout, true);
}

static long sys_epoll_pwait2(long epfd, long events, long maxevents, long tsp, long a5, long a6){
	(void)a5; (void)a6;
	int64_t ms = -1;
	if(tsp){
		struct { long sec; long nsec; } ts;
		if(copy_from_user(&ts, (void*)tsp, sizeof(ts)))return -EFAULT;
		if(ts.sec < 0 || ts.nsec < 0)return -EINVAL;
		ms = (int64_t)ts.sec * 1000 + (int64_t)(ts.nsec / 1000000);
	}
	return sys_epoll_wait_common(epfd, events, maxevents, ms, true);
}

/*
 * int select(int nfds, fd_set *r, fd_set *w, fd_set *e, struct timeval *timeout)
 * int pselect6(int nfds, fd_set *r, fd_set *w, fd_set *e, const struct timespec *ts, const sigset_t *mask)
 * 复用 poll 的就绪判定: 控制台按 TTY_ReadReady 判定, 管道按 pipeReady, 普通文件恒就绪
 */
#define KSEL_BYTES 128//fd_set = 1024bit
#define KSEL_IN    0x1
#define KSEL_OUT   0x2
#define KSEL_EXC   0x4

//返回0表示fd有效, *revents 填入已就绪事件; 返回-1表示fd无效
static int sel_fd_check(long fd, int want, int *revents){
	if(!current_task || fd < 0 || fd >= MAX_FD){
		*revents = 0;
		return -1;
	}
	short rv = PollFdReady(fd, (short)(want | KSEL_EXC));
	if(rv & FSPOLL_NVAL){
		*revents = 0;
		return -1;
	}
	*revents = (((rv & FSPOLL_IN) ? KSEL_IN : 0) | ((rv & FSPOLL_OUT) ? KSEL_OUT : 0)) & want;
	return 0;
}

static long select_common(long nfds, long rfd, long wfd, long efd, uint64_t timeout_ms, _Bool have_timeout){
	if(nfds < 0)return -EINVAL;
	unsigned char rb[KSEL_BYTES], wb[KSEL_BYTES], eb[KSEL_BYTES];
	unsigned char ro[KSEL_BYTES], wo[KSEL_BYTES], eo[KSEL_BYTES];
	memset(rb, 0, sizeof(rb)); memset(wb, 0, sizeof(wb)); memset(eb, 0, sizeof(eb));
	unsigned long nset = ((unsigned long)nfds + 7) / 8;
	if(nset > KSEL_BYTES)nset = KSEL_BYTES;
	if(rfd && copy_from_user(rb, (void*)rfd, nset))return -EFAULT;
	if(wfd && copy_from_user(wb, (void*)wfd, nset))return -EFAULT;
	if(efd && copy_from_user(eb, (void*)efd, nset))return -EFAULT;
	uint64_t start = SYSTEM_TimerTicks;
	for(;;){
		memset(ro, 0, sizeof(ro)); memset(wo, 0, sizeof(wo)); memset(eo, 0, sizeof(eo));
		int cnt = 0;
		long lim = nfds < MAX_FD ? nfds : MAX_FD;
		for(long fd = 0; fd < lim; fd++){
			int want = 0;
			if(rfd && (rb[fd >> 3] & (1 << (fd & 7))))want |= KSEL_IN;
			if(wfd && (wb[fd >> 3] & (1 << (fd & 7))))want |= KSEL_OUT;
			if(efd && (eb[fd >> 3] & (1 << (fd & 7))))want |= KSEL_EXC;
			if(!want)continue;
			int rv = 0;
			if(sel_fd_check(fd, want | KSEL_EXC, &rv) < 0)continue;//无效fd: 不置位
			if(rv & KSEL_IN){ ro[fd >> 3] |= (unsigned char)(1 << (fd & 7)); cnt++; }
			if(rv & KSEL_OUT){ wo[fd >> 3] |= (unsigned char)(1 << (fd & 7)); cnt++; }
			if(rv & KSEL_EXC){ eo[fd >> 3] |= (unsigned char)(1 << (fd & 7)); cnt++; }
		}
		if(cnt > 0){
			if(rfd && copy_to_user((void*)rfd, ro, nset))return -EFAULT;
			if(wfd && copy_to_user((void*)wfd, wo, nset))return -EFAULT;
			if(efd && copy_to_user((void*)efd, eo, nset))return -EFAULT;
			return cnt;
		}
		if(have_timeout && timeout_ms == 0)return 0;
		int64_t left = -1;
		if(have_timeout){
			uint64_t elapsed = (SYSTEM_TimerTicks - start) * 10;
			if(elapsed >= timeout_ms)return 0;
			left = (int64_t)(timeout_ms - elapsed);
		}
		int w = PollWait(left);
		if(w == POLL_WAIT_TIMEOUT)return 0;
		if(w == POLL_WAIT_INTR)return -EINTR;
	}
}

static long sys_select(long nfds, long rfd, long wfd, long efd, long timeout, long a6){
	(void)a6;
	uint64_t ms = 0;
	_Bool have = false;
	if(timeout){
		struct { long sec; long usec; } tv;
		if(copy_from_user(&tv, (void*)timeout, sizeof(tv)))return -EFAULT;
		if(tv.sec < 0 || tv.usec < 0)return -EINVAL;
		ms = (uint64_t)tv.sec * 1000 + (uint64_t)(tv.usec / 1000);
		have = true;
	}
	return select_common(nfds, rfd, wfd, efd, ms, have);
}

static long sys_pselect6(long nfds, long rfd, long wfd, long efd, long tsp, long a6){
	(void)a6;//sigmask 暂不支持(不阻塞待投递信号)
	uint64_t ms = 0;
	_Bool have = false;
	if(tsp){
		struct { long sec; long nsec; } ts;
		if(copy_from_user(&ts, (void*)tsp, sizeof(ts)))return -EFAULT;
		if(ts.sec < 0 || ts.nsec < 0)return -EINVAL;
		ms = (uint64_t)ts.sec * 1000 + (uint64_t)(ts.nsec / 1000000);
		have = true;
	}
	return select_common(nfds, rfd, wfd, efd, ms, have);
}

/*
 * int rt_sigaction(int signum, const struct sigaction *act, struct sigaction *oldact, size_t sigsetsize)
 * 存储信号动作表
 */
static long sys_rt_sigaction(long signum, long act, long oldact, long sigsetsize, long a5, long a6){
	(void)a5; (void)a6;
	return SignalDoSigaction(signum, act, oldact, sigsetsize);
}

/*
 * int rt_sigtimedwait(const sigset_t *set, siginfo_t *info, const struct timespec *timeout, size_t sigsetsize)
 * 等待集合中的信号, 返回信号编号; 超时返回-EAGAIN
 */
static long sys_rt_sigtimedwait(long set, long info, long timeout, long sigsetsize, long a5, long a6){
	(void)a5; (void)a6;
	return SignalDoSigtimedwait(set, info, timeout, sigsetsize);
}

/*
 * long rt_sigreturn(void)
 * 用户restorer执行, 从信号帧恢复上下文
 */
static long sys_rt_sigreturn(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	return SignalReturn();
}

/*
 * int kill(pid_t pid, int sig)
 */
static long sys_kill(long pid, long sig, long c, long a4, long a5, long a6){
	(void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ESRCH;
	if(sig < 0 || sig > 64)return -EINVAL;
	pid_t kpid = (pid_t)pid;
	pid_t sender = current_task->pid;
	//pid>0，发给指定进程
	if(kpid > 0){
		task_struct *t = TaskFind(kpid);
		if(!t)return -ESRCH;
		if(sig)SignalSend(t,(int)sig,SI_USER,sender,0);
		return 0;
	}
	//pid=0，发给本进程组
	if(kpid == 0){
		if(sig)SignalSend(current_task, (int)sig, SI_USER, sender, 0);
		return 0;
	}
	//pid=-1，广播给除init与自身外的全部任务
	if(kpid == -1){
		task_struct *victims[64];
		int n = TaskGetAll(victims, 64);
		for(int i = 0;i < n;i++){
			task_struct *t = victims[i];
			if(!t || t == current_task)continue;
			if(t->pid <= 1)continue;
			if(!t->mm)continue;
			if(sig)SignalSend(t, (int)sig, SI_USER, sender, 0);
		}
		return 0;
	}
	//pid<-1，发给进程组-pid
	task_struct *g = TaskFind(-kpid);
	if(!g)return -ESRCH;
	if(sig)SignalSend(g, (int)sig, SI_USER, sender, 0);
	return 0;
}

/*
 * int tgkill(pid_t tgid, pid_t tid, int sig) / int tkill(pid_t tid, int sig)
 */
static long sys_tgkill(long tgid, long tid, long sig, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(tgid <= 0 || tid <= 0)return -EINVAL;
	if(sig < 0 || sig > 64)return -EINVAL;
	task_struct *t = TaskFind((pid_t)tid);
	if(!t)return -ESRCH;
	if(t->tgid != (pid_t)tgid)return -ESRCH;
	if(sig == 0)return 0;
	SignalSend(t, (int)sig, SI_TKILL, current_task ? current_task->pid : 0, 0);
	return 0;
}

static long sys_tkill(long tid, long sig, long c, long a4, long a5, long a6){
	(void)c;
	return sys_tgkill(tid, tid, sig, a4, a5, a6);
}

/*
 * int sigaltstack(const stack_t *ss, stack_t *old_ss)
 * 无信号处理: 接受设置, 清零旧值(stack_t=24字节)
 */
static long sys_sigaltstack(long ss, long old_ss, long a3, long a4, long a5, long a6){
	(void)ss; (void)a3; (void)a4; (void)a5; (void)a6;
	if(old_ss){
		char zero[24];
		memset(zero, 0, sizeof(zero));
		if(copy_to_user((void*)old_ss, zero, sizeof(zero)))return -EFAULT;
	}
	return 0;
}

#define LINUX_CAPABILITY_VERSION_3  0x20080522U

typedef struct linux_cap_header {
	uint32_t version;
	int      pid;
} linux_cap_header_t;

typedef struct linux_cap_data {
	uint32_t effective;
	uint32_t permitted;
	uint32_t inheritable;
} linux_cap_data_t;

/*
 * int capget(cap_user_header_t hdrp, cap_user_data_t datap)
 */
static long sys_capget(long hdrp, long datap, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!hdrp)return -EFAULT;
	linux_cap_header_t hdr;
	if(copy_from_user(&hdr, (void*)hdrp, sizeof(hdr)))return -EFAULT;
	if(hdr.version != LINUX_CAPABILITY_VERSION_3){
		hdr.version = LINUX_CAPABILITY_VERSION_3;
		if(copy_to_user((void*)hdrp, &hdr, sizeof(hdr)))return -EFAULT;
		return -EINVAL;
	}
	if(!datap)return 0;//只查版本号
	for(int i = 0;i < 2;i ++){
		linux_cap_data_t d;
		d.effective   = 0xFFFFFFFFU;
		d.permitted   = 0xFFFFFFFFU;
		d.inheritable = 0;
		if(copy_to_user((void*)((uintptr_t)datap + (uint64_t)i * sizeof(d)), &d, sizeof(d)))return -EFAULT;
	}
	return 0;
}

/*
 * int capset(cap_user_header_t hdrp, const cap_user_data_t datap)
 */
static long sys_capset(long hdrp, long datap, long a3, long a4, long a5, long a6){
	(void)datap; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!hdrp)return -EFAULT;
	linux_cap_header_t hdr;
	if(copy_from_user(&hdr, (void*)hdrp, sizeof(hdr)))return -EFAULT;
	if(hdr.version != LINUX_CAPABILITY_VERSION_3){
		hdr.version = LINUX_CAPABILITY_VERSION_3;
		if(copy_to_user((void*)hdrp, &hdr, sizeof(hdr)))return -EFAULT;
		return -EINVAL;
	}
	return 0;
}

/*
 * int prctl(int option, ...)
 * 只接受systemd等程序常用的选项,其余-EINVAL
 */
static long sys_prctl(long option, long a2, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	switch(option){
		case 1:{//PR_SET_PDEATHSIG: 暂不跟踪父进程死亡
			return 0;
		}
		case 2:{//PR_GET_PDEATHSIG
			if(a2){
				long sig = 0;
				if(copy_to_user((void*)a2, &sig, sizeof(sig)))return -EFAULT;
			}
			return 0;
		}
		case 15:{//PR_SET_NAME
			if(!current_task)return -EINVAL;
			char name[16];
			memset(name, 0, sizeof(name));
			if(strncpy_from_user(name, (const void*)a2, sizeof(name)) < 0)return -EFAULT;
			memcpy(current_task->name, name, sizeof(name));
			return 0;
		}
		case 16:{//PR_GET_NAME
			if(!current_task)return -EINVAL;
			if(copy_to_user((void*)a2, current_task->name, sizeof(current_task->name)))return -EFAULT;
			return 0;
		}
		case 22:  //PR_SET_SECCOMP: 暂不过滤系统调用
		case 23:  //PR_CAPBSET_DROP: 不记账,直接接受
		case 36:  //PR_SET_CHILD_SUBREAPER
		case 8:   //PR_SET_KEEPCAPS
		case 28:  //PR_SET_SECUREBITS
		case 4:   //PR_SET_DUMPABLE
		case 14:  //PR_SET_TIMING
		case 29:  //PR_SET_TIMERSLACK
		case 33:  //PR_MCE_KILL
		case 41:  //PR_SET_THP_DISABLE
		case 31:  //PR_TASK_PERF_EVENTS_DISABLE
		case 32:  //PR_TASK_PERF_EVENTS_ENABLE
			return 0;
		case 7:   //PR_GET_KEEPCAPS
		case 27:  //PR_GET_SECUREBITS
		case 13:  //PR_GET_TIMING
		case 34:  //PR_MCE_KILL_GET
		case 42:  //PR_GET_THP_DISABLE
			return 0;
		//PR_GET_DUMPABLE
		case 3:{
			if(a2){
				int v = 1;
				if(copy_to_user((void*)a2, &v, sizeof(v)))return -EFAULT;
			}
			return 0;
		}
		//PR_GET_TIMERSLACK
		case 30:{
			if(a2){
				int v = 50000;
				if(copy_to_user((void*)a2, &v, sizeof(v)))return -EFAULT;
			}
			return 0;
		}
		case 24:  //PR_CAPBSET_READ: 声称拥有全部能力
			return 1;
		case 38:{//PR_SET_NO_NEW_PRIVS
			if(!current_task)return -EINVAL;
			if(a2 != 1)return -EINVAL;
			current_task->no_new_privs = 1;
			return 0;
		}
		case 39://PR_GET_NO_NEW_PRIVS
			return current_task ? current_task->no_new_privs : 0;
		case 37:{//PR_GET_CHILD_SUBREAPER
			if(a2){
				int v = 0;
				if(copy_to_user((void*)a2, &v, sizeof(v)))return -EFAULT;
			}
			return 0;
		}
		default:
			return -EINVAL;
	}
}

/*
 * int personality(unsigned long persona)
 *
 */
static long sys_personality(long persona, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(persona != 0 && persona != 0xffffffffUL && persona != (0xffffffffUL | 0x8000000UL))return -EINVAL;
	return 0;
}

/*
 * pid_t gettid(void)
 */
static long sys_gettid(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -1;
	return current_task->pid;
}

/*
 * int sched_getaffinity(pid_t pid, size_t cpusetsize, cpu_set_t *mask)
 * 单核, 返回1个CPU
 */
static long sys_sched_getaffinity(long pid, long cpusetsize, long mask, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(cpusetsize < 8)return -EINVAL;
	if(!mask)return -EFAULT;
	if(pid != 0){
		task_struct *t = TaskFind((pid_t)pid);
		if(!t)return -ESRCH;
	}
	uint64_t cm = 1;//只有CPU0
	if(copy_to_user((void*)mask, &cm, sizeof(cm)))return -EFAULT;
	return (long)sizeof(cm);
}
/*DeepSeek V4 Pro-END*/

/*
 * int nanosleep(const struct timespec *req, struct timespec *rem)
 */
static long sys_nanosleep(long req, long rem, long unused, long a4, long a5, long a6){	(void)unused; (void)a4; (void)a5; (void)a6;
	timespec_t ts;
	if (!req) return -EFAULT;
	if (copy_from_user(&ts, (void*)req, sizeof(ts))) return -EFAULT;
	if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000L) return -EINVAL;
	uint64_t ms = (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
	uint64_t t0 = SYSTEM_TimerTicks;
	msleep(ms);
	if(SignalPending()){
		uint64_t elapsed = (SYSTEM_TimerTicks - t0) * 10;
		uint64_t remain = (elapsed < ms) ? (ms - elapsed) : 0;
		if(rem){
			timespec_t rt;
			rt.tv_sec = (long)(remain / 1000);
			rt.tv_nsec = (long)((remain % 1000) * 1000000L);
			if(copy_to_user((void*)rem, &rt, sizeof(rt)))return -EFAULT;
		}
		return -EINTR;
	}
	if (rem) {
		timespec_t zero = {0, 0};
		if (copy_to_user((void*)rem, &zero, sizeof(zero))) return -EFAULT;
	}
	return 0;
}

//用户任务退出
void UserTaskExit(long status){
	if(current_task && current_task->mm){
		if(current_task == init_task && (int)status == -1)panic("Init failed: cannot execute init");
		if(current_task->clear_child_tid){
			uint32_t zero = 0;
			copy_to_user(current_task->clear_child_tid, &zero, sizeof(zero));
			FutexWakeAddr((uintptr_t)current_task->clear_child_tid, 0x7FFFFFFF);//唤醒pthread_join
		}
		TTY_TermRestoreOnExit(current_task->pid);//改过终端模式就把它恢复回来
		if(current_task->files){
			FdTablePut(current_task->files);//共享表只减引用
			current_task->files = NULL;
		}
		current_task->exit_code = (int)status;//保存退出码
		TaskExit();//退出任务
	}
	SYSTEM_STOP();
}

//进程退出
static long __attribute__((noreturn)) do_exit(long status){
	UserTaskExit(status);
}

/*
 * void _exit(int status)
 * 退出当前线程
 */
static long sys_exit(long status, long b, long c, long a4, long a5, long a6){
	(void)b; (void)c; (void)a4; (void)a5; (void)a6;
	do_exit(status);
}

/*
 * void exit_group(int status)
 * 退出整个线程组
 */
static long __attribute__((noreturn)) sys_exit_group(long status, long b, long c, long a4, long a5, long a6){
	(void)b; (void)c; (void)a4; (void)a5; (void)a6;
	task_struct *self = current_task;
	if(self){
		static task_struct *sib[TASK_GROUP_MAX];
		int n = TaskGetAll(sib, TASK_GROUP_MAX);
		for(int i = 0;i < n;i ++){
			task_struct *t = sib[i];
			if(!t || t == self)continue;
			if(t->tgid != self->tgid)continue;
			SignalSend(t, SIGKILL, SI_USER, self->pid, 0);
		}
	}
	do_exit(status);
}

/*
 * pid_t getpid(void)
 * 系统调用:getpid
*/
static long sys_getpid(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if (!current_task) return -1;
	return (long)current_task->tgid;//线程返回线程组号
}

/*
 * pid_t getppid(void)
 * 获取父进程ID
 */
static long sys_getppid(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return 0;
	//线程自身没有父进程记录, 回落到线程组组长
	if(current_task->parent <= 0 && current_task->tgid != current_task->pid){
		task_struct *g = TaskFind(current_task->tgid);
		if(g)return (long)g->parent;
	}
	return (long)current_task->parent;
}

/*
 * uid_t getuid(void)
 * 获取真实用户ID
 */
static long sys_getuid(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return 0;
	return (long)current_task->cred.uid;
}

/*
 * int syslog(int type, char *bufp, int len)
 */
#define SYSLOG_ACTION_CLOSE           0
#define SYSLOG_ACTION_OPEN            1
#define SYSLOG_ACTION_READ            2
#define SYSLOG_ACTION_READ_ALL        3
#define SYSLOG_ACTION_READ_CLEAR      4
#define SYSLOG_ACTION_CLEAR           5
#define SYSLOG_ACTION_CONSOLE_OFF     6
#define SYSLOG_ACTION_CONSOLE_ON      7
#define SYSLOG_ACTION_CONSOLE_LEVEL   8
#define SYSLOG_ACTION_SIZE_UNREAD     9
#define SYSLOG_ACTION_SIZE_BUFFER    10
static long sys_syslog(long type, long bufp, long len, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	switch((int)type){
	case SYSLOG_ACTION_CLOSE:
	case SYSLOG_ACTION_OPEN:
	case SYSLOG_ACTION_CONSOLE_OFF:
	case SYSLOG_ACTION_CONSOLE_ON:
	case SYSLOG_ACTION_CONSOLE_LEVEL:
		return 0;
	case SYSLOG_ACTION_SIZE_BUFFER:
		return (long)printk_klog_size();
	case SYSLOG_ACTION_SIZE_UNREAD:
		return (long)printk_klog_unread_size();
	case SYSLOG_ACTION_CLEAR:
		printk_klog_clear();
		return 0;
	case SYSLOG_ACTION_READ_ALL:
	case SYSLOG_ACTION_READ_CLEAR: {
		if(!bufp || len <= 0)return -EINVAL;
		int64_t cap = len > (1 << 20) ? (1 << 20) : len;
		int pages = (int)((cap + PAGE_SIZE - 1) / PAGE_SIZE);
		char *kb = (char*)Pmm_MallocVirt(pages);
		if(!kb)return -ENOMEM;
		int64_t n = printk_klog_read_all(kb, cap);
		if(n > 0 && copy_to_user((void*)bufp, kb, (uint64_t)n))n = -EFAULT;
		Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kb), pages);
		if(n >= 0 && (int)type == SYSLOG_ACTION_READ_CLEAR)printk_klog_clear();
		return (long)n;
	}
	default:
		break;
	}
	return -EINVAL;
}

/*
 * int getgroups(int size, gid_t list[])
 * 获取附加组列表, size为0时只返回个数
 */
static long sys_getgroups(long size, long list, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOSYS;
	int ksize = (int)size;
	uint32_t n = current_task->cred.ngroups;
	if(ksize == 0)return (long)n;
	if(ksize < 0 || (uint32_t)ksize < n)return -EINVAL;
	//逐个复制gid
	for(uint32_t i = 0;i < n;i++){
		uint32_t g = current_task->cred.groups[i];
		if(copy_to_user((uint32_t*)list + i, &g, sizeof(g)))return -EFAULT;
	}
	return (long)n;
}

/*
 * int setgroups(size_t size, const gid_t *list)
 * 设置附加组列表, 仅root可用
 */
static long sys_setgroups(long size, long list, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOSYS;
	if(size < 0 || size > (long)CRED_NGROUPS_MAX)return -EINVAL;
	uint32_t tmp[CRED_NGROUPS_MAX];
	//size为0时list可以为NULL
	for(uint32_t i = 0;i < (uint32_t)size;i++){
		if(copy_from_user(&tmp[i], (uint32_t*)list + i, sizeof(uint32_t)))return -EFAULT;
	}
	return CredSetGroups(&current_task->cred, (uint32_t)size, tmp);
}

/*
 * uid_t geteuid(void)
 * 获取有效用户ID
 */
static long sys_geteuid(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return 0;
	return (long)current_task->cred.euid;
}

/*
 * gid_t getgid(void)
 * 获取真实组ID
 */
static long sys_getgid(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return 0;
	return (long)current_task->cred.gid;
}

/*
 * gid_t getegid(void)
 * 获取有效组ID
 */
static long sys_getegid(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return 0;
	return (long)current_task->cred.egid;
}

/*
 * int setuid(uid_t uid) / int setgid(gid_t gid)
 * 改身份
 */
static long sys_setuid(long uid, long b, long c, long a4, long a5, long a6){
	(void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return CredSetUid(&current_task->cred, (uint32_t)uid);
}

static long sys_setgid(long gid, long b, long c, long a4, long a5, long a6){
	(void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return CredSetGid(&current_task->cred, (uint32_t)gid);
}

/*
 * int setreuid(uid_t ruid, uid_t euid)
 */
static long sys_setreuid(long ruid, long euid, long c, long a4, long a5, long a6){
	(void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return CredSetReUid(&current_task->cred, (uint32_t)ruid, (uint32_t)euid);
}

/*
 * int setregid(gid_t rgid, gid_t egid)
 */
static long sys_setregid(long rgid, long egid, long c, long a4, long a5, long a6){
	(void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return CredSetReGid(&current_task->cred, (uint32_t)rgid, (uint32_t)egid);
}

/*
 * int setresuid(uid_t ruid, uid_t euid, uid_t suid)
 */
static long sys_setresuid(long ruid, long euid, long suid, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return CredSetResUid(&current_task->cred, (uint32_t)ruid, (uint32_t)euid, (uint32_t)suid);
}

/*
 * int setresgid(gid_t rgid, gid_t egid, gid_t sgid)
 */
static long sys_setresgid(long rgid, long egid, long sgid, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return CredSetResGid(&current_task->cred, (uint32_t)rgid, (uint32_t)egid, (uint32_t)sgid);
}

/*
 * int setfsuid(uid_t uid)
 * 设置文件系统检查用的用户ID
 */
static long sys_setfsuid(long uid, long a2, long a3, long a4, long a5, long a6){
   (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
   if(!current_task)return -EPERM;
   return (long)CredSetFsUid(&current_task->cred, (uint32_t)uid);
}

/*
 * int setfsgid(gid_t gid)
 * 设置文件系统检查用的组ID
 */
static long sys_setfsgid(long gid, long a2, long a3, long a4, long a5, long a6){
   (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
   if(!current_task)return -EPERM;
   return (long)CredSetFsGid(&current_task->cred, (uint32_t)gid);
}

/*
 * pid_t wait4(pid_t pid, int *wstatus, int options, struct rusage *ru)
 * 等待子进程退出并回收其资源
 */
long sys_waitpid(long pid, long wstatus, long options, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ECHILD;
	pid_t child_pid = (pid_t)pid;
	if(child_pid == 0 || child_pid < -1)child_pid = -1;
	task_struct *zombie;
	for(;;){
		if(child_pid <= 0 && !TaskHasChild(current_task->pid) && !PtraceHasTracee(current_task->pid))return -ECHILD;
		//0.tracer正在等子进程的ptrace停止事件
		{
			task_struct *st = PtraceFindStopped(current_task->pid, child_pid);
			if(st){
				int code = (((unsigned)st->ptrace_stop_sig & 0xFF) << 8) | 0x7F;
				if(st->ptrace_event >= PTRACE_EVENT_EXEC)code |= ((unsigned)st->ptrace_event << 16);
				st->ptrace_reported = 1;
				if(wstatus && copy_to_user((void*)wstatus, &code, sizeof(code)))return -EFAULT;
				return st->pid;
			}
		}
		//0b.报告作业控制停止的子进程
		{
			task_struct *js = JobFindStopped(current_task->pid, child_pid);
			if(js && ((options & WUNTRACED) || js->ptracer)){
				int jcode = (((unsigned)js->job_stop_sig & 0xFF) << 8) | 0x7F;
				js->job_reported = 1;
				if(wstatus && copy_to_user((void*)wstatus, &jcode, sizeof(jcode)))return -EFAULT;
				return js->pid;
			}
		}
		//1.先扫描已退出的僵尸子进程
		zombie = TaskFindZombie(current_task->pid, child_pid);
		if(zombie)break;
		//2.指定子进程不存在则报错
		if(child_pid > 0 && !TaskFindChild(current_task->pid, child_pid) && !PtraceHasTracee(current_task->pid))return -ECHILD;
		//3.WNOHANG:不阻塞
		if(options & WNOHANG)return 0;
		//已被要求致命终止就不能再睡下去
		if(current_task->sigpending & (1ULL << SIGKILL))UserTaskExit(128 + SIGKILL);
		//有可投递信号则中断等待
		if(SignalPending()){
			if(current_task->wait_node.prev && current_task->wait_node.next){
				current_task->wait_node.prev->next = current_task->wait_node.next;
				current_task->wait_node.next->prev = current_task->wait_node.prev;
				current_task->wait_node.prev = NULL;
				current_task->wait_node.next = NULL;
			}
			current_task->state = TASK_RUNNING;
			return -EINTR;
		}
		//4.挂到当前任务的子进程等待队列
		wait_queue_head_t *wq = &current_task->child_wq;
		current_task->wait_node.prev = wq->prev;
		current_task->wait_node.next = wq;
		wq->prev->next = &current_task->wait_node;
		wq->prev = &current_task->wait_node;
		current_task->state = TASK_BLOCKED;
		//5.双检:挂队列期间子进程可能已退出/停止,或有信号到达
		zombie = TaskFindZombie(current_task->pid, child_pid);
		{
			int wake = zombie != NULL;
			if(!wake){
				task_struct *ps = PtraceFindStopped(current_task->pid, child_pid);
				task_struct *js2 = JobFindStopped(current_task->pid, child_pid);
				if(ps || (js2 && ((options & WUNTRACED) || js2->ptracer)) || SignalPending())wake = 1;
			}
			if(wake){
				//节点可能已被唤醒者摘走,只摘仍在队列里的
				if(current_task->wait_node.prev && current_task->wait_node.next){
					current_task->wait_node.prev->next = current_task->wait_node.next;
					current_task->wait_node.next->prev = current_task->wait_node.prev;
					current_task->wait_node.prev = NULL;
					current_task->wait_node.next = NULL;
				}
				current_task->state = TASK_RUNNING;
				continue;
			}
		}
		schedule();//让出CPU,被子进程退出唤醒后重新扫描
	}
	//回收僵尸
	int code;
	if(zombie->sig_exit > 0)code = zombie->sig_exit & 0x7F;
	else code = (zombie->exit_code & 0xFF) << 8;
	pid_t ret = zombie->pid;
	if(wstatus){
		if(copy_to_user((void*)wstatus, &code, sizeof(code)))return -EFAULT;
	}
	if(current_task){
		current_task->cutime_us += zombie->utime_us + zombie->cutime_us;
		current_task->cstime_us += zombie->stime_us + zombie->cstime_us;
	}
	if(a4){
		long ru[18];
		fill_rusage(ru, zombie->utime_us + zombie->cutime_us, zombie->stime_us + zombie->cstime_us);
		if(copy_to_user((void*)a4, ru, sizeof(ru)))return -EFAULT;
	}
	if(!(options & WNOWAIT))TaskKill(zombie);//释放内核栈/mm/task_struct
	return ret;
}

/*DeepSeek-V4.1-Flash*/
/*
 * int waitid(idtype_t idtype, id_t id, siginfo_t *infop, int options)
 *
 * systemd 的 wait_for_terminate() 走 waitid, 只用到 P_PID + WEXITED(+WNOHANG)。
 * siginfo_t 在 x86_64 上是 128 字节, 这里只填 SIGCHLD 需要的字段。
 */
static long sys_waitid(long idtype, long id, long infop, long options, long rusage, long a6){
	(void)rusage; (void)a6;
	if(!current_task || !current_task->mm)return -ECHILD;
	pid_t child_pid;
	if(idtype == P_PID){
		child_pid = (pid_t)id;
	}else if(idtype == P_PIDFD){
		long p = AnonPidFdPid((int)id);
		if(p <= 0)return -ECHILD;
		child_pid = (pid_t)p;
	}else if(idtype == P_PGID || idtype == P_ALL){
		child_pid = -1;
	}else{
		return -EINVAL;
	}
	task_struct *zombie;
	for(;;){
		zombie = TaskFindZombie(current_task->pid, child_pid);
		if(zombie)break;
		if(child_pid > 0 && !TaskFindChild(current_task->pid, child_pid))return -ECHILD;
		//已被要求致命终止就不能再睡下去
		if(current_task->sigpending & (1ULL << SIGKILL))UserTaskExit(128 + SIGKILL);
		if(options & WNOHANG){
			//没有子进程可回收:按 Linux 语义返回 0 并把 siginfo 清零
			if(infop){
				uint8_t si[128];
				memset(si, 0, sizeof(si));
				if(copy_to_user((void*)infop, si, sizeof(si)))return -EFAULT;
			}
			return 0;
		}
		if(SignalPending()){
			if(current_task->wait_node.prev && current_task->wait_node.next){
				current_task->wait_node.prev->next = current_task->wait_node.next;
				current_task->wait_node.next->prev = current_task->wait_node.prev;
				current_task->wait_node.prev = NULL;
				current_task->wait_node.next = NULL;
			}
			current_task->state = TASK_RUNNING;
			return -EINTR;
		}
		//挂到子进程等待队列,被子进程退出唤醒
		wait_queue_head_t *wq = &current_task->child_wq;
		current_task->wait_node.prev = wq->prev;
		current_task->wait_node.next = wq;
		wq->prev->next = &current_task->wait_node;
		wq->prev = &current_task->wait_node;
		current_task->state = TASK_BLOCKED;
		zombie = TaskFindZombie(current_task->pid, child_pid);//双检
		if(zombie){
			if(current_task->wait_node.prev && current_task->wait_node.next){
				current_task->wait_node.prev->next = current_task->wait_node.next;
				current_task->wait_node.next->prev = current_task->wait_node.prev;
				current_task->wait_node.prev = NULL;
				current_task->wait_node.next = NULL;
			}
			current_task->state = TASK_RUNNING;
			break;
		}
		schedule();
	}
	_Bool killed = (zombie->sig_exit > 0);
	int si_code  = killed ? CLD_KILLED : CLD_EXITED;
	int si_status= killed ? (zombie->sig_exit & 0x7F) : (zombie->exit_code & 0xFF);
	pid_t zp = zombie->pid;
	if(!(options & WNOWAIT))TaskKill(zombie);
	if(infop){
		uint8_t si[128];
		int32_t v;
		memset(si, 0, sizeof(si));
		v = SIGCHLD;      memcpy(si + 0,  &v, 4);//si_signo
		v = 0;            memcpy(si + 4,  &v, 4);//si_errno
		v = si_code;      memcpy(si + 8,  &v, 4);//si_code
		v = (int32_t)zp;  memcpy(si + 16, &v, 4);//si_pid
		v = 0;            memcpy(si + 20, &v, 4);//si_uid
		v = si_status;    memcpy(si + 24, &v, 4);//si_status
		if(copy_to_user((void*)infop, si, sizeof(si)))return -EFAULT;
	}
	return 0;
}

/*
 * int close_range(unsigned first, unsigned last, unsigned flags)
 */
static long sys_close_range(long first, long last, long flags, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	if(first < 0 || last < 0 || first > last)return -EINVAL;
	if(flags & ~(long)(CLOSE_RANGE_UNSHARE | CLOSE_RANGE_CLOEXEC))return -EINVAL;
	if(last >= MAX_FD)last = MAX_FD - 1;
	for(long fd = first; fd <= last; fd ++){
		if(!current_task->files[fd].used)continue;
		if(flags & CLOSE_RANGE_CLOEXEC)current_task->files[fd].flags |= O_CLOEXEC;
		else fd_close_one(fd);
	}
	return 0;
}

/*
 * int pause(void)
 * 阻塞到有信号可投递, 恒返回 -EINTR
 */
static long sys_pause(long a1, long a2, long a3, long a4, long a5, long a6){
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EINTR;
	for(;;){
		if(SignalPending())return -EINTR;
		int w = PollWait(-1);
		if(w == POLL_WAIT_INTR)return -EINTR;
		if(SignalPending())return -EINTR;
	}
}
/*DeepSeek-V4.1-Flash-END*/

static long sys_alarm(long seconds, long a2, long a3, long a4, long a5, long a6){
	(void)seconds; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	return 0;
}

static long sys_noop_ok(long a1, long a2, long a3, long a4, long a5, long a6){
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	return 0;
}

//int flock(int fd, int op)
static long sys_flock(long fd, long op, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task || fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	if(op & ~(LOCK_SH | LOCK_EX | LOCK_NB | LOCK_UN))return -EINVAL;
	return 0;
}

//int mincore(void *addr, size_t len, unsigned char *vec)
static long sys_mincore(long addr, long len, long vec, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOMEM;
	if(len <= 0)return -EINVAL;
	if((uint64_t)addr & (PAGE_SIZE - 1))return -EINVAL;
	mm_struct *mm = current_task->mm;
	uint64_t start = (uint64_t)addr;
	uint64_t pages = ((uint64_t)len + PAGE_SIZE - 1) / PAGE_SIZE;
	uint8_t one[256];
	memset(one, 1, sizeof(one));
	uint64_t done = 0;
	while(done < pages){
		uint64_t n = pages - done;
		if(n > sizeof(one))n = sizeof(one);
		//区间内每一页都必须落在某个VMA里
		for(uint64_t k = 0;k < n;k ++){
			uint64_t va = start + (done + k) * PAGE_SIZE;
			int found = 0;
			struct list_node *pos = mm->mmap.next;
			while(pos != &mm->mmap){
				vm_area_t *v = (vm_area_t*)pos;
				if((va >= v->vm_start) && (va < v->vm_end)){ found = 1; break; }
				pos = pos->next;
			}
			if(!found)return -ENOMEM;
		}
		if(copy_to_user((char*)vec + done, one, n))return -EFAULT;
		done += n;
	}
	return 0;
}

//int unshare(int flags) / int setns(int fd, int nstype)
static long sys_unshare(long flags, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	const long known = 0x7E000000L | 0x20000L | 0x02000000L | 0x04000000L | 0x00020000L | 0x400L;
	if(flags & ~known)return -EINVAL;
	if(flags & 0x00020000L)return -ENOSYS;
	//CLONE_FILES
	if(flags & 0x400L){
		int r = FdTableUnshare();
		if(r)return r;
	}
	return 0;
}

static long sys_setns(long fd, long nstype, long a3, long a4, long a5, long a6){
	(void)fd; (void)nstype; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EPERM;
	return 0;
}

static long sys_faccessat2(long dirfd, long path, long mode, long flags, long a5, long a6){
	return sys_faccessat(dirfd, path, mode, flags, a5, a6);
}

static long sys_fchmodat2(long dirfd, long path, long mode, long flags, long a5, long a6){
	return sys_fchmodat(dirfd, path, mode, flags, a5, a6);
}

static long sys_fallocate(long fd, long mode, long off, long len, long a5, long a6){
	(void)a5; (void)a6;
	if(mode != 0)return -EOPNOTSUPP;
	if(off < 0 || len <= 0)return -EINVAL;
	if(!current_task || fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
	fs_file_t *ff = &current_task->files[fd];
	uint64_t need = (uint64_t)off + (uint64_t)len;
	if(ff->anon){
		if(AnonMemFdSize(ff->anon) >= need)return 0;
		return AnonTruncate(ff->anon, need) == 0 ? 0 : -EIO;
	}
	if(!ff->inode || !ff->f)return 0;
	if(ff->inode->i_size >= need)return 0;
	return FsTruncate(ff, need);
}

static long sys_xattr_nodata(long a1, long a2, long a3, long a4, long a5, long a6){
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	return -ENODATA;
}

static long sys_xattr_empty(long a1, long a2, long a3, long a4, long a5, long a6){
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	return 0;
}

static long sys_sched_prio_bound(long policy, long a2, long a3, long a4, long a5, long a6){
	(void)policy; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	return 0;
}

static long sys_settimeofday(long tv, long tz, long a3, long a4, long a5, long a6){
	(void)tv; (void)tz; (void)a3; (void)a4; (void)a5; (void)a6;
	return 0;
}

static long sys_flistxattr(long fd, long list, long size, long a4, long a5, long a6){
	(void)fd; (void)list; (void)size; (void)a4; (void)a5; (void)a6;
	return 0;
}

static long sys_xattr_unsupported(long a1, long a2, long a3, long a4, long a5, long a6){
	(void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	return -EOPNOTSUPP;
}

typedef long (*syscall_fn)(long, long, long, long, long, long);
static syscall_fn syscall_table[SYSCALL_TABLE_SIZE];

//系统调用分发器
long syscall_dispatch(long num, long a1, long a2, long a3, long a5, long a6){
   if(num < 0 || num >= SYSCALL_TABLE_SIZE)return -ENOSYS;
#ifdef DEBUG_SYSCALL_PROGRAM
   if(strcmp(current_task->name,DEBUG_SYSCALL_PROGRAM_NAME) == 0)printk(PRINTK_INFO ":%ld(%lx,%lx,%lx,%lx,%lx)", num, a1, a2, a3, a5, a6);
#endif
   //获取处理函数
   syscall_fn fn = syscall_table[num];
   if(!fn)return -ENOSYS;
   TaskAcctTime(1);//进入内核前的用户态时间
   if(current_task)current_task->acct_mode = 0;
   long a4 = *(long*)(user_kernel_stack_top - 128 + 40);
   PtraceSyscallEntry(num, a1, a2, a3, a4, a5, a6);//被跟踪时可能在入口停下
   long ret = fn(a1, a2, a3, a4, a5, a6);//调用处理函数
   PtraceSyscallExit(ret);//被跟踪时可能在出口停下
   JobStopWait();//被SIGSTOP停住时阻塞在这里
   TaskAcctTime(0);//本次系统调用消耗的内核态时间
   if(current_task)current_task->acct_mode = 1;
	return ret;
}


/*
 * void *brk(void *addr)
 * 设置/获取program break(堆顶)
 */
static long sys_brk(long addr, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOMEM;
	mm_struct *mm = current_task->mm;
	uintptr_t new_brk = (uintptr_t)addr;
	uintptr_t cur = (mm->brk < mm->start_brk) ? mm->start_brk : mm->brk;
	if(new_brk == 0)return (long)cur;//为0时查询当前brk
	if(new_brk < mm->start_brk)return (long)cur;//不能低于start_brk
	if(new_brk >= USER_MMAP_BASE)return (long)cur;//不能越过mmap区下限
	if(new_brk > cur && vmm_range_overlap(mm, cur, new_brk))return (long)cur;//新堆不能压到已有映射
	if(new_brk < cur){
		uintptr_t start = (new_brk + PAGE_SIZE - 1) & PAGE_MASK;
		uintptr_t end = (cur + PAGE_SIZE - 1) & PAGE_MASK;
		if(end > start)vmm_munmap(mm, start, end - start);
	}
	mm->brk = new_brk;//更新brk
	return (long)new_brk;
}

/*
 * void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
 * 支持匿名私有映射与文件私有映射
 */
//把内核数据写入mm的已映射页(文件映射填充用)
static int mmap_write_mem(mm_struct *mm, uintptr_t vaddr, const void *src, uint64_t len){
    while(len){
        uintptr_t page = vaddr & PAGE_MASK;
        uintptr_t off  = vaddr & (PAGE_SIZE - 1);
        uint64_t chunk = len;
        if(chunk > PAGE_SIZE - off) chunk = PAGE_SIZE - off;
        uintptr_t *pte = (uintptr_t*)get_pte((uintptr_t)mm->pgd, page, 0, 0);
        if(!pte || !pte_is_present(*pte)) return -1;
        memcpy((void*)PHYS_TO_VIRT(pte_get_paddr(*pte) + off), src, chunk);
        vaddr += chunk;
        src = (const uint8_t*)src + chunk;
        len -= chunk;
    }
    return 0;
}

static long sys_mmap(long addr, long length, long prot, long flags, long fd, long offset){
	if(!current_task || !current_task->mm)return -ENOMEM;
	if(length <= 0)return -EINVAL;
	if(offset & (PAGE_SIZE - 1))return -EINVAL;//文件偏移必须页对齐
	fs_file_t *ff = NULL;
	if((long)fd >= 0 && !(flags & MAP_ANONYMOUS)){
		//校验fd与权限
		if(fd < 0 || fd >= MAX_FD || !current_task->files[fd].used)return -EBADF;
		if((current_task->files[fd].flags & O_ACCMODE) == O_WRONLY)return -EACCES;
		ff = &current_task->files[fd];
		if(!ff->anon && !ff->f)return -ENODEV;//管道/控制台等没有可映射的存储对象
		if(!ff->anon && (flags & MAP_SHARED) && (prot & PROT_WRITE) && (ff->flags & O_ACCMODE) == O_RDONLY)return -EACCES;//共享可写映射要求fd本身可写
	}
	//权限转换
	uint64_t vm_flags = 0;
	if(prot & PROT_READ) vm_flags |= VM_READ;
	if(prot & PROT_WRITE) vm_flags |= VM_WRITE;
	if(prot & PROT_EXEC) vm_flags |= VM_EXEC;
	if(flags & MAP_SHARED) vm_flags |= VM_SHARED;
	//确定映射地址
	uintptr_t vaddr;
	uint64_t bytes = ((uint64_t)length + PAGE_SIZE - 1) & PAGE_MASK;
	if(flags & MAP_FIXED){
		if(addr == 0 || ((uintptr_t)addr & (PAGE_SIZE - 1)))return -EINVAL;
		vaddr = (uintptr_t)addr;
		if(vaddr + bytes > USER_VADDR_MAX)return -EINVAL;
		if(vmm_munmap(current_task->mm, vaddr, (uint64_t)length))return -ENOMEM;//munmap失败时不能继续建新VMA, 否则会在残留映射上叠出重叠区间
	}else{
		uintptr_t hint = (addr != 0) ? (uintptr_t)addr : current_task->mm->mmap_hint;
		vaddr = vmm_find_gap(current_task->mm, hint, bytes);
		if(!vaddr && addr != 0)vaddr = vmm_find_gap(current_task->mm, current_task->mm->mmap_hint, bytes);
		if(!vaddr)return -ENOMEM;
		current_task->mm->mmap_hint = vaddr + bytes;
	}
	//普通文件映射,只登记VMA,页在缺页时按需从文件读入(惰性)
	if(ff && !ff->anon){
		if(vmm_mmap_vma(current_task->mm, vaddr, (uint64_t)length, vm_flags))return -ENOMEM;
		vm_area_t *vma = find_vma(current_task->mm, vaddr);
		if(!vma || vma->vm_start != vaddr || vma->vm_end != vaddr + bytes){
			vmm_munmap(current_task->mm, vaddr, (uint64_t)length);
			return -ENOMEM;
		}
		vmm_file_t *vf = vmm_file_open(ff);
		if(!vf){
			vmm_munmap(current_task->mm,vaddr,(uint64_t)length);
			return -ENOMEM;
		}
		vma->vm_file  = vf;
		vma->vm_pgoff = (uint64_t)offset / PAGE_SIZE;
		return (long)vaddr;
	}
	//私有匿名映射只建VMA,物理页缺页时分配
	if(!ff && !(vm_flags & VM_SHARED)){
		if(vmm_mmap_vma(current_task->mm, vaddr, (uint64_t)length, vm_flags))return -ENOMEM;
		return (long)vaddr;
	}
	if(vmm_mmap(current_task->mm, vaddr, (uint64_t)length, vm_flags)) return -ENOMEM;
	//匿名对象,仍用一次性复制,保持原有行为
	if(ff && ff->anon){
		if(flags & MAP_SHARED){
			vm_area_t *av = find_vma(current_task->mm, vaddr);
			if(av){
				av->vm_anon = ff->anon;
				av->vm_anon_off = (uint64_t)offset;
				AnonGet(ff->anon);
			}
		}
		uint64_t remain = (uint64_t)length;
		uint64_t off = 0;
		const uint64_t BIG = 32 * PAGE_SIZE;
		void *kbuf = Pmm_MallocVirt(32);
		if(!kbuf)return -ENOMEM;
		int64_t saved = AnonSeek(ff->anon, 0, SEEK_CUR);
		AnonSeek(ff->anon, (int64_t)offset, SEEK_SET);
		while(remain){
			uint64_t chunk = remain > BIG ? BIG : remain;
			int64_t n = AnonRead(ff->anon, kbuf, chunk);
			if(n <= 0)break;//EOF，剩余保持零
			if(mmap_write_mem(current_task->mm, vaddr + off, kbuf, (uint64_t)n))break;
			off += (uint64_t)n;
			remain -= (uint64_t)n;
		}
		AnonSeek(ff->anon, saved, SEEK_SET);
		Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), 32);
	}
	return (long)vaddr;
}

/*
 * int msync(void *addr, size_t length, int flags)
 * 把文件映射的脏页写回文件
 */
static long sys_msync(long addr, long length, long flags, long a4, long a5, long a6){
	(void)flags; (void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -EINVAL;
	if((uintptr_t)addr & (PAGE_SIZE - 1))return -EINVAL;
	if(length <= 0)return 0;
	if((uintptr_t)addr >= USER_VADDR_MAX)return -EINVAL;
	vmm_msync(current_task->mm, (uintptr_t)addr, (uintptr_t)addr + (uint64_t)length);
	return 0;
}

/*
 * int munmap(void *addr, size_t length)
 */
static long sys_munmap(long addr, long length, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -EINVAL;
	if(length <= 0)return -EINVAL;
	if((uintptr_t)addr & (PAGE_SIZE - 1))return -EINVAL;
	if((uintptr_t)addr >= USER_VADDR_MAX)return -ENOMEM;//REEDX-202610-002修复:地址必须用户态
	return vmm_munmap(current_task->mm, (uintptr_t)addr, (uint64_t)length);
}

/*
 * int mprotect(void *addr, size_t len, int prot)
 */
static long sys_mprotect(long addr, long len, long prot, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOMEM;
	if(len <= 0)return -EINVAL;
	if((uintptr_t)addr & (PAGE_SIZE - 1))return -EINVAL;
	if((uintptr_t)addr >= USER_VADDR_MAX)return -ENOMEM;//REEDX-202610-001修复:地址必须用户态
	uint64_t vm_flags = 0;
	if(prot & PROT_READ) vm_flags |= VM_READ;
	if(prot & PROT_WRITE) vm_flags |= VM_WRITE;
	if(prot & PROT_EXEC) vm_flags |= VM_EXEC;
	return vmm_mprotect(current_task->mm, (uintptr_t)addr, (uint64_t)len, vm_flags);
}

/*
 * int arch_prctl(int code, unsigned long addr)
 * 设置/读取FS段基址(用户态TLS)
 */
static long sys_arch_prctl(long code, long addr, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EINVAL;
	if(code == ARCH_SET_FS){
		if((uintptr_t)addr >= USER_VADDR_MAX)return -EPERM;//必须是用户态地址
		cli();
		current_task->fs_base = (uint64_t)addr;
		wrmsr(IA32_FS_BASE, (uint64_t)addr);//直接写入FS基址MSR
		sti();
		return 0;
	}
	if(code == ARCH_GET_FS){
		//把FS基址写到用户指针*addr, 成功返回0
		if(!addr)return -EFAULT;
		uint64_t fs = current_task->fs_base;
		if(copy_to_user((void*)addr, &fs, sizeof(fs)))return -EFAULT;
		return 0;
	}
	return -EINVAL;
}

/*
 * int set_tid_address(int *tidptr)
 * 注册clear_child_tid指针, 返回当前PID
 */
static long sys_set_tid_address(long tidptr, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -ENOSYS;
	current_task->clear_child_tid = (int*)tidptr;
	return current_task->pid;
}

/*
 * int uname(struct utsname *buf)
 * 返回系统信息
 */
static long sys_uname(long name, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!name)return -EFAULT;
	if(copy_to_user((void*)name,&system_utsname,sizeof(system_utsname)) != 0)return -EFAULT;
	return 0;
}

/*
 * int eventfd2(unsigned int initval, int flags)
 * 创建eventfd
 */
static long sys_eventfd2(long initval, long flags, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	return AnonEventFd((uint32_t)initval, (int)flags);
}

struct k_itimerspec {long interval_sec,interval_nsec,value_sec,value_nsec;};

/*
 * int timerfd_create(int clockid, int flags)
 * 创建timerfd
 */
static long sys_timerfd_create(long clockid, long flags, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	return AnonTimerFdCreate((int)clockid, (int)flags);
}

/*
 * int timerfd_settime(int fd, int flags, const struct itimerspec *new_value, struct itimerspec *old_value)
 * 设置定时器
 */
static long sys_timerfd_settime(long fd, long flags, long newv, long oldv, long a5, long a6){
	(void)a5; (void)a6;
	if(!newv)return -EINVAL;
	struct k_itimerspec ns;
	if(copy_from_user(&ns, (void*)newv, sizeof(ns)))return -EFAULT;
	if((ns.interval_sec < 0) || (ns.interval_nsec < 0) || (ns.value_sec < 0) || (ns.value_nsec < 0))return -EINVAL;
	if(ns.interval_nsec >= 1000000000L || ns.value_nsec >= 1000000000L)return -EINVAL;
	//先取旧值再装载
	if(oldv){
		uint64_t ov = 0,oi = 0;
		if(AnonTimerFdGetTime((int)fd,&ov,&oi) == 0){
			struct k_itimerspec os;
			os.interval_sec = (long)(oi / 1000000000ULL);
			os.interval_nsec = (long)(oi % 1000000000ULL);
			os.value_sec = (long)(ov / 1000000000ULL);
			os.value_nsec = (long)(ov % 1000000000ULL);
			if(copy_to_user((void*)oldv, &os, sizeof(os)))return -EFAULT;
		}
	}
	uint64_t value_ns = ((uint64_t)ns.value_sec * 1000000000ULL + (uint64_t)ns.value_nsec);
	uint64_t interval_ns = ((uint64_t)ns.interval_sec * 1000000000ULL + (uint64_t)ns.interval_nsec);
	_Bool abstime = (flags & 1) != 0;
	_Bool disarm  = (value_ns == 0);
	return AnonTimerFdSetTime((int)fd, value_ns, interval_ns, disarm, abstime);//装载定时器
}

/**
 * int timerfd_gettime(int fd, struct itimerspec *cur_value)
 * 获取定时器当前值
 */
static long sys_timerfd_gettime(long fd, long curv, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!curv)return -EINVAL;
	//查询剩余时间与间隔
	uint64_t v = 0,it = 0;
	int r = AnonTimerFdGetTime((int)fd,&v,&it);
	if(r)return r;
	struct k_itimerspec os;
	os.interval_sec = (long)(it / 1000000000ULL);
	os.interval_nsec = (long)(it % 1000000000ULL);
	os.value_sec = (long)(v / 1000000000ULL);
	os.value_nsec = (long)(v % 1000000000ULL);
	if(copy_to_user((void*)curv,&os,sizeof(os)))return -EFAULT;
	return 0;
}

/*
 * int signalfd4(int fd, const sigset_t *mask, size_t sizemask, int flags)
 * 创建signalfd
 */
static long sys_signalfd4(long fd, long mask, long sizemask, long flags, long a5, long a6){
	(void)a5; (void)a6;
	if(!mask)return -EINVAL;
	if(sizemask < 8)return -EINVAL;
	uint64_t um = 0;
	if(copy_from_user(&um, (void*)mask, sizeof(um)))return -EFAULT;
	if(!current_task)return -EBADF;
	return AnonSignalFd((int)fd, SIGSET_FROM_USER(um), (int)flags);
}

/*
 * int pidfd_open(pid_t pid, unsigned int flags)
 * 创建pidfd
 */
static long sys_pidfd_open(long pid, long flags, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	return AnonPidFdOpen(pid,(int)flags);
}

/*
 * int pidfd_send_signal(int pidfd, int sig, siginfo_t *info, unsigned int flags)
 * 通过pidfd向进程发送信号
 */
static long sys_pidfd_send_signal(long pidfd, long sig, long info, long flags, long a5, long a6){
	(void)info; (void)flags; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	return AnonPidFdSignal((int)pidfd, (int)sig);
}

/*
 * int inotify_init1(int flags)
 * 创建inotify实例
 */
static long sys_inotify_init1(long flags, long a2, long a3, long a4, long a5, long a6){
	(void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	return AnonInotifyInit((int)flags);
}

/*
 * int inotify_add_watch(int fd, const char *pathname, uint32_t mask)
 * 添加监视项
 */
static long sys_inotify_add_watch(long fd, long pathname, long mask, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!pathname)return -EFAULT;
	char kpath[256];
	if(strncpy_from_user(kpath, (void*)pathname, sizeof(kpath)) < 0)return -EFAULT;
	return AnonInotifyAddWatch((int)fd, kpath, (uint32_t)mask);
}

/*
 * int inotify_rm_watch(int fd, int wd)
 * 删除监视项
 */
static long sys_inotify_rm_watch(long fd, long wd, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	return AnonInotifyRmWatch((int)fd, (int)wd);
}

//从用户空间拷出路径名
static long sk_copy_path(long uaddr, long addrlen, char *out, int outsz){
	if(!uaddr)return -EFAULT;
	if(addrlen < 3)return -EINVAL;
	ksockaddr_un_t ka;
	memset(&ka, 0, sizeof(ka));
	long n = addrlen < (long)sizeof(ka) ? addrlen : (long)sizeof(ka);
	if(copy_from_user(&ka, (void*)uaddr, (unsigned long)n))return -EFAULT;
	if(ka.sun_family != AF_UNIX)return -EAFNOSUPPORT;
	int len = (int)n - (int)sizeof(uint16_t);
	if(len <= 0)return -EINVAL;
	if(len > outsz - 2)len = outsz - 2;
	memcpy(out,ka.sun_path,(unsigned long)len);
	if(len > 1 && out[0] == '\0')out[0] = '@';//抽象地址: 首字节NUL换成'@'
	out[len] = 0;
	return 0;
}

//把内核sockaddr回写给用户
static long sockaddr_to_user(long uaddr, long uaddrlen, const void *ka, int klen){
	if(!uaddr || !uaddrlen)return -EFAULT;
	int ulen = 0;
	if(copy_from_user(&ulen, (void*)uaddrlen, sizeof(ulen)))return -EFAULT;
	if(ulen < 0)return -EINVAL;
	int n = ulen < klen ? ulen : klen;
	if(n > 0 && copy_to_user((void*)uaddr, ka, (unsigned long)n))return -EFAULT;
	if(copy_to_user((void*)uaddrlen, &klen, sizeof(klen)))return -EFAULT;
	return 0;
}

/*
 * int socket(int family, int type, int protocol)
 * 创建套接字
 */
static long sys_socket(long family, long type, long proto, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!current_task)return -EBADF;
	return SockCreate((int)family,(int)type,(int)proto);
}

/*
 * int socketpair(int family, int type, int protocol, int sv[2])
 * 创建套接字对
 */
static long sys_socketpair(long family, long type, long proto, long usv, long a5, long a6){
	(void)a5; (void)a6;
	if(!usv)return -EFAULT;
	long fds[2] = {0,0};
	int r = SockPair((int)family, (int)type, (int)proto, &fds[0], &fds[1]);
	if(r)return r;
	int ufds[2] = {(int)fds[0],(int)fds[1]};
	if(copy_to_user((void*)usv,ufds,sizeof(ufds)))return -EFAULT;
	return 0;
}

/*
 * int bind(int fd, const struct sockaddr *addr, socklen_t addrlen)
 * 绑定地址
 */
static long sys_bind(long fd, long uaddr, long addrlen, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
   if(!uaddr)return -EFAULT;
   uint16_t fam = 0;
   if(copy_from_user(&fam, (void*)uaddr, sizeof(fam)))return -EFAULT;
   if(fam == AF_NETLINK){
       ksockaddr_nl_t nl;
       memset(&nl, 0, sizeof(nl));
       long n = addrlen < (long)sizeof(nl) ? addrlen : (long)sizeof(nl);
       if(n < 4)return -EINVAL;
       if(copy_from_user(&nl, (void*)uaddr, (unsigned long)n))return -EFAULT;
       return SockBindNetlink((int)fd, nl.nl_pid, nl.nl_groups);
   }
   char path[108];
   long r = sk_copy_path(uaddr, addrlen, path, (int)sizeof(path));
    if(r)return r;
    //符号链接要还原成真实路径
    if(path[0] == '/'){
        char real[256];
        if(FsRealPath(path, real, (int)sizeof(real)) == 0 && real[0] == '/' && strlen(real) < sizeof(path))strcpy(path, real);
    }
    return SockBind((int)fd, path);
}

/*
 * int listen(int fd, int backlog)
 * 监听
 */
static long sys_listen(long fd, long backlog, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	return SockListen((int)fd, (int)backlog);
}

/*
 * int connect(int fd, const struct sockaddr *addr, socklen_t addrlen)
 * 连接
 */
static long sys_connect(long fd, long uaddr, long addrlen, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
   if(!uaddr)return -EFAULT;
   uint16_t fam = 0;
   if(copy_from_user(&fam, (void*)uaddr, sizeof(fam)))return -EFAULT;
   if(fam == AF_NETLINK)return 0;
   char path[108];
   long r = sk_copy_path(uaddr, addrlen, path, (int)sizeof(path));
    if(r)return r;
    //符号链接要还原成真实路径
    if(path[0] == '/'){
        char real[256];
        if(FsRealPath(path, real, (int)sizeof(real)) == 0 && real[0] == '/' && strlen(real) < sizeof(path))strcpy(path, real);
    }
    return SockConnect((int)fd, path);
}

/*
 * int accept4(int fd, struct sockaddr *addr, socklen_t *addrlen, int flags)
 * 接受连接
 */
static long sys_accept(long fd, long uaddr, long uaddrlen, long flags, long a5, long a6){
	(void)a5; (void)a6;
	if(flags & ~(long)(0x800 | 0x80000))return -EINVAL;
	int nfd = SockAccept((int)fd);
	if(nfd < 0)return nfd;
	if(current_task && nfd >= 0 && nfd < MAX_FD){
		if(flags & 0x800)current_task->files[nfd].flags |= O_NONBLOCK;
		if(flags & 0x80000)current_task->files[nfd].flags |= O_CLOEXEC;
	}
	if(uaddr){
		ksockaddr_un_t ka;
		int len = 0;
		memset(&ka, 0, sizeof(ka));
		ka.sun_family = AF_UNIX;
		SockGetName(nfd, &ka, &len, false);
		if(len <= 0)len = (int)sizeof(uint16_t);
		if(len > (int)sizeof(ka))len = (int)sizeof(ka);
		if(sockaddr_to_user(uaddr, uaddrlen, &ka, len))return -EFAULT;
	}
	return nfd;
}

/*
 * int shutdown(int fd, int how)
 * 关闭套接字
 */
static long sys_shutdown(long fd, long how, long a3, long a4, long a5, long a6){
	(void)a3; (void)a4; (void)a5; (void)a6;
	return SockShutdown((int)fd, (int)how);
}

/*
 * int getsockname(int fd, struct sockaddr *addr, socklen_t *addrlen)
 * 获取本地地址
 */
static long sys_getsockname(long fd, long uaddr, long uaddrlen, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!uaddr || !uaddrlen)return -EFAULT;
   if(SockIsNetlink((int)fd)){
       uint32_t pid = 0, groups = 0;
       int nr = SockGetNameNetlink((int)fd, &pid, &groups);
       if(nr)return nr;
       ksockaddr_nl_t nl;
       memset(&nl, 0, sizeof(nl));
       nl.nl_family = AF_NETLINK;
       nl.nl_pid    = pid;
       nl.nl_groups = groups;
       uint32_t cap = 0;
       if(copy_from_user(&cap, (void*)uaddrlen, sizeof(cap)))return -EFAULT;
       uint32_t n = cap < (uint32_t)sizeof(nl) ? cap : (uint32_t)sizeof(nl);
       if(copy_to_user((void*)uaddr, &nl, (unsigned long)n))return -EFAULT;
       uint32_t out = (uint32_t)sizeof(nl);
       if(copy_to_user((void*)uaddrlen, &out, sizeof(out)))return -EFAULT;
       return 0;
   }
   ksockaddr_un_t ka;
   int len = 0;
   int r = SockGetName((int)fd, &ka, &len, false);
	if(r){
		if(!SockFromFd((int)fd) && !SockIsNetlink((int)fd))return r;
		memset(&ka, 0, sizeof(ka));
		ka.sun_family = AF_UNIX;
		len = (int)sizeof(ka.sun_family);
	}
	return sockaddr_to_user(uaddr, uaddrlen, &ka, len);
}

/*
 * int getpeername(int fd, struct sockaddr *addr, socklen_t *addrlen)
 * 获取对端地址
 */
static long sys_getpeername(long fd, long uaddr, long uaddrlen, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!uaddr || !uaddrlen)return -EFAULT;
	ksockaddr_un_t ka;
	int len = 0;
	int r = SockGetName((int)fd, &ka, &len, true);
	if(r)return r;
	return sockaddr_to_user(uaddr, uaddrlen, &ka, len);
}

/*
 * int setsockopt(int fd, int level, int optname, const void *optval, socklen_t optlen)
 * 设置套接字选项
 */
static long sys_setsockopt(long fd, long level, long optname, long uval, long ulen, long a6){
	(void)a6;
	if(ulen < 0)return -EINVAL;
	if(!uval && ulen > 0)return -EFAULT;
	char buf[64];
	memset(buf, 0, sizeof(buf));
	if(uval && ulen > 0){
		long n = ulen < (long)sizeof(buf) ? ulen : (long)sizeof(buf);
		if(copy_from_user(buf, (void*)uval, (unsigned long)n))return -EFAULT;
		ulen = n;
	}
	return SockSetOpt((int)fd, (int)level, (int)optname, buf, (int)ulen);
}

/*
 * int getsockopt(int fd, int level, int optname, void *optval, socklen_t *optlen)
 * 获取套接字选项
 */
static long sys_getsockopt(long fd, long level, long optname, long uval, long ulen, long a6){
	(void)a6;
	if(!uval || !ulen)return -EFAULT;
	int len = 0;
	if(copy_from_user(&len, (void*)ulen, sizeof(len)))return -EFAULT;
	char buf[64];
	memset(buf, 0, sizeof(buf));
	if(len < 0)return -EINVAL;
	if(len > (int)sizeof(buf))len = (int)sizeof(buf);
	int r = SockGetOpt((int)fd, (int)level, (int)optname, buf, &len);
	if(r)return r;
	if(len < 0)len = 0;
	if(len > (int)sizeof(buf))len = (int)sizeof(buf);
	if(copy_to_user((void*)uval, buf, (unsigned long)len))return -EFAULT;
	if(copy_to_user((void*)ulen, &len, sizeof(len)))return -EFAULT;
	return 0;
}

static long sk_send_common(long fd, long buf, long len){
	if(len < 0)return -EINVAL;
	if(len == 0)return 0;
	char sbuf[512];
	long cap = len > 8192 ? 8192 : len;
	char *kbuf = sbuf;
	int pages = 0;
	if(cap > (long)sizeof(sbuf)){
		pages = (int)((cap + PAGE_SIZE - 1) / PAGE_SIZE);
		kbuf = (char*)Pmm_MallocVirt(pages);
		if(!kbuf)return -ENOMEM;
	}
	long total = 0;
	while(total < len){
		long chunk = len - total;
		if(chunk > cap)chunk = cap;
		if(copy_from_user(kbuf, (void*)(buf + total), (unsigned long)chunk)){
			if(pages)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
			return -EFAULT;
		}
		int64_t n = SockSend((int)fd, kbuf, (uint64_t)chunk);
		if(n < 0){
			if(pages)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
			return total ? total : (long)n;
		}
		total += (long)n;
		if(n < chunk)break;
	}
	if(pages)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
	return total;
}

static long sk_recv_common(long fd, long buf, long len){
	if(len < 0)return -EINVAL;
	char kbuf[512];
	long want = len < (long)sizeof(kbuf) ? len : (long)sizeof(kbuf);
	int64_t n = SockRecv((int)fd, kbuf, (uint64_t)want);
	if(n <= 0)return (long)n;
	if(copy_to_user((void*)buf, kbuf, (unsigned long)n))return -EFAULT;
	return (long)n;
}

/*
 * ssize_t sendto(int fd, const void *buf, size_t len, int flags, const struct sockaddr *dst, socklen_t dstlen)
 * 发送数据
 */
static long sys_sendto(long fd, long buf, long len, long flags, long a5, long a6){
	(void)flags;
	if(len < 0)return -EINVAL;
	char dst[108];
	dst[0] = 0;
	_Bool have_dst = false;
	if(a5){
		ksockaddr_un_t ka;
		memset(&ka, 0, sizeof(ka));
		long n = (a6 > 0 && a6 < (long)sizeof(ka)) ? a6 : (long)sizeof(ka);
		if(copy_from_user(&ka, (void*)a5, (unsigned long)n))return -EFAULT;
		if(ka.sun_family == AF_UNIX && n > (long)sizeof(uint16_t)){
			int pl = (int)n - (int)sizeof(uint16_t);
			if(pl > (int)sizeof(dst) - 1)pl = (int)sizeof(dst) - 1;
			if(pl > 0){
				if(ka.sun_path[0] == '\0'){
					if(pl > 1){
						dst[0] = '@';
						memcpy(dst + 1, ka.sun_path + 1, (unsigned long)pl - 1);
						dst[pl] = 0;
						have_dst = true;
					}
				}else{
					memcpy(dst, ka.sun_path, (unsigned long)pl);
					dst[pl] = 0;
					have_dst = true;
				}
			}
		}
	}
	if(!have_dst)return sk_send_common(fd, buf, len);
	long want = len > 8192 ? 8192 : len;
	char sbuf[512];
	int pages = 0;
	char *kbuf = sbuf;
	if(want > (long)sizeof(sbuf)){
		pages = (int)((want + PAGE_SIZE - 1) / PAGE_SIZE);
		kbuf = (char*)Pmm_MallocVirt(pages);
		if(!kbuf)return -ENOMEM;
	}
	if(copy_from_user(kbuf, (void*)buf, (unsigned long)want)){
		if(pages)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
		return -EFAULT;
	}
	long r = (long)SockSendTo((int)fd, kbuf, (uint64_t)want, dst);
	if(pages)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
	return r;
}

/*
 * ssize_t recvfrom(int fd, void *buf, size_t len, int flags, struct sockaddr *src, socklen_t *srclen)
 * 接收数据
 */
static long sys_recvfrom(long fd, long buf, long len, long flags, long a5, long a6){
	(void)a6;
	if(len < 0)return -EINVAL;
	if(flags & MSG_PEEK){
		int64_t plen = SockRecvPeek((int)fd, NULL, 0);
		if(plen <= 0)return (long)plen;
		if((flags & MSG_TRUNC) || !buf)return (long)plen;
		long want = len > 8192 ? 8192 : len;
		char sbuf[512];
		int pages = 0;
		char *pbuf = sbuf;
		if(want > (long)sizeof(sbuf)){
			pages = (int)((want + PAGE_SIZE - 1) / PAGE_SIZE);
			pbuf = (char*)Pmm_MallocVirt(pages);
			if(!pbuf)return -ENOMEM;
		}
		int64_t n = SockRecvPeek((int)fd, pbuf, (uint64_t)want);
		if(n > 0){
			long out = (long)n < len ? (long)n : len;
			if(copy_to_user((void*)buf, pbuf, (unsigned long)out))n = -EFAULT;
			else n = out;
		}
		if(pages)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)pbuf), pages);
		return (long)n;
	}
	long want = len > 8192 ? 8192 : len;
	char sbuf[512];
	int pages = 0;
	char *kbuf = sbuf;
	if(want > (long)sizeof(sbuf)){
		pages = (int)((want + PAGE_SIZE - 1) / PAGE_SIZE);
		kbuf = (char*)Pmm_MallocVirt(pages);
		if(!kbuf)return -ENOMEM;
	}
	char from[108];
	from[0] = 0;
	int64_t rn = SockRecvFrom((int)fd, kbuf, (uint64_t)want, from);
	if(rn > 0 && copy_to_user((void*)buf, kbuf, (unsigned long)rn))rn = -EFAULT;
	if(pages)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
	if(rn <= 0)return (long)rn;
	if(a5){
		ksockaddr_un_t ka;
		memset(&ka, 0, sizeof(ka));
		ka.sun_family = AF_UNIX;
		int pl = (int)strlen(from);
		if(pl > (int)sizeof(ka.sun_path) - 1)pl = (int)sizeof(ka.sun_path) - 1;
		memcpy(ka.sun_path, from, (unsigned long)pl);
		int alen = (int)(sizeof(uint16_t) + pl + 1);
		if(sockaddr_to_user(a5, a6, &ka, alen))return -EFAULT;
	}
	return (long)rn;
}

#define SENDMSG_MAX_LEN (16u * 1024u)//sendmsg/recvmsg单次拼包上限
#define SENDMSG_IOV_MAX 1024u//iovec段数上限

static long sys_sendmsg(long fd, long msg, long flags, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!msg)return -EFAULT;
	struct { void *name; uint32_t namelen; void *iov; uint64_t iovlen; void *control; uint64_t controllen; uint32_t flags; } mh;
	if(copy_from_user(&mh, (void*)msg, sizeof(mh)))return -EFAULT;
	//目标地址(数据报)
	char dst[108];
	uint32_t nl_groups = 0, nl_pid = 0;
	dst[0] = 0;
	if(mh.name && mh.namelen >= 3){
		ksockaddr_un_t ka;
		memset(&ka, 0, sizeof(ka));
		long n = mh.namelen < (long)sizeof(ka) ? (long)mh.namelen : (long)sizeof(ka);
		if(copy_from_user(&ka, mh.name, (unsigned long)n))return -EFAULT;
		if(ka.sun_family == AF_UNIX && n > (long)sizeof(uint16_t)){
			int pl = (int)n - (int)sizeof(uint16_t);
			if(pl > (int)sizeof(dst) - 1)pl = (int)sizeof(dst) - 1;
			if(pl > 0){
				if(ka.sun_path[0] == '\0'){
					if(pl > 1){ dst[0] = '@'; memcpy(dst + 1, ka.sun_path + 1, (unsigned long)pl - 1); dst[pl] = 0; }
				}else{ memcpy(dst, ka.sun_path, (unsigned long)pl); dst[pl] = 0; }
			}
		}else if(ka.sun_family == AF_NETLINK){
			ksockaddr_nl_t nl;
			memset(&nl, 0, sizeof(nl));
			long n2 = mh.namelen < (long)sizeof(nl) ? (long)mh.namelen : (long)sizeof(nl);
			if(copy_from_user(&nl, mh.name, (unsigned long)n2))return -EFAULT;
			nl_groups = nl.nl_groups;
			nl_pid    = nl.nl_pid;
		}
	}
	//控制消息(SCM_RIGHTS / SCM_CREDENTIALS)
	char *ctl = NULL;
	uint64_t ctllen = 0;
	if(mh.control && mh.controllen){
		ctllen = mh.controllen > 512 ? 512 : mh.controllen;
		ctl = Pmm_MallocVirt(1);
		if(!ctl)return -ENOMEM;
		if(copy_from_user(ctl, mh.control, (unsigned long)ctllen)){
			Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
			return -EFAULT;
		}
	}
	char dummy = 0;
	if(!mh.iov || mh.iovlen == 0){
		int64_t n;
		if(SockIsNetlink((int)fd))n = SockNetlinkSend((int)fd, &dummy, 0, nl_groups, nl_pid);
		else n = SockSendMsg((int)fd, &dummy, 0, ctl, ctllen, dst[0] ? dst : NULL, (int)(flags & MSG_DONTWAIT));
		if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
		return (long)n;
	}
	if(mh.iovlen > SENDMSG_IOV_MAX){
		if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
		return -EMSGSIZE;
	}
	//先把所有iovec拼成一条消息
	uint64_t want = 0;
	for(uint64_t i = 0; i < mh.iovlen; i ++){
		struct { void *base; uint64_t len; } iov;
		if(copy_from_user(&iov, (char*)mh.iov + i * sizeof(iov), sizeof(iov))){
			if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
			return -EFAULT;
		}
		want += iov.len;
		if(want > SENDMSG_MAX_LEN)want = SENDMSG_MAX_LEN;
	}
	if(!want){
		int64_t n;
		if(SockIsNetlink((int)fd))n = SockNetlinkSend((int)fd, &dummy, 0, nl_groups, nl_pid);
		else n = SockSendMsg((int)fd, &dummy, 0, ctl, ctllen, dst[0] ? dst : NULL, (int)(flags & MSG_DONTWAIT));
		if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
		return (long)n;
	}
	int pages = (int)((want + PAGE_SIZE - 1) / PAGE_SIZE);
	char *kbuf = (char*)Pmm_MallocVirt(pages);
	if(!kbuf){
		if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
		return -ENOMEM;
	}
	uint64_t off = 0;
	for(uint64_t i = 0; i < mh.iovlen && off < want; i ++){
		struct { void *base; uint64_t len; } iov;
		if(copy_from_user(&iov, (char*)mh.iov + i * sizeof(iov), sizeof(iov))){
			Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
			if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
			return -EFAULT;
		}
		if(!iov.len)continue;
		uint64_t chunk = iov.len > want - off ? want - off : iov.len;
		if(copy_from_user(kbuf + off, iov.base, (unsigned long)chunk)){
			Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
			if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
			return -EFAULT;
		}
		off += chunk;
	}
	int64_t n;
	if(SockIsNetlink((int)fd)){
		n = SockNetlinkSend((int)fd, kbuf, off, nl_groups, nl_pid);
	}else{
		n = SockSendMsg((int)fd, kbuf, off, ctl, ctllen, dst[0] ? dst : NULL, (int)(flags & MSG_DONTWAIT));
	}
	Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
	if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
	return (long)n;
}

/*
 * ssize_t recvmsg(int fd, struct msghdr *msg, int flags)
 * 接收数据并回填控制消息
 */
static long sys_recvmsg(long fd, long msg, long flags, long a4, long a5, long a6){
	(void)a4; (void)a5; (void)a6;
	if(!msg)return -EFAULT;
	struct { void *name; uint32_t namelen; void *iov; uint64_t iovlen; void *control; uint64_t controllen; uint32_t flags; } mh;
	if(copy_from_user(&mh, (void*)msg, sizeof(mh)))return -EFAULT;
	//MSG_PEEK, 拷出数据但不消费
	if(flags & MSG_PEEK){
		//按各段iovec总容量窥探
		uint64_t pcap = 0;
		for(uint64_t i = 0; mh.iov && i < mh.iovlen && i < 64; i ++){
			struct { void *base; uint64_t len; } iov;
			if(copy_from_user(&iov, (char*)mh.iov + i * sizeof(iov), sizeof(iov)))return -EFAULT;
			pcap += iov.len;
			if(pcap > SENDMSG_MAX_LEN)pcap = SENDMSG_MAX_LEN;
		}
		if(pcap){
			int ppages = (int)((pcap + PAGE_SIZE - 1) / PAGE_SIZE);
			char *pbuf = (char*)Pmm_MallocVirt(ppages);
			if(!pbuf)return -ENOMEM;
			int64_t pn = SockRecvPeek((int)fd, pbuf, pcap);
			if(pn <= 0){
				Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)pbuf), ppages);
				return (long)pn;
			}
			//分散到各段iovec
			uint64_t poff = 0;
			for(uint64_t i = 0; i < mh.iovlen && poff < (uint64_t)pn; i ++){
				struct { void *base; uint64_t len; } iov;
				if(copy_from_user(&iov, (char*)mh.iov + i * sizeof(iov), sizeof(iov))){
					Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)pbuf), ppages);
					return -EFAULT;
				}
				if(!iov.len)continue;
				uint64_t c = iov.len > (uint64_t)pn - poff ? (uint64_t)pn - poff : iov.len;
				if(copy_to_user(iov.base, pbuf + poff, (unsigned long)c)){
					Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)pbuf), ppages);
					return -EFAULT;
				}
				poff += c;
			}
			Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)pbuf), ppages);
		}
		int64_t plen = SockRecvPeek((int)fd, NULL, 0);
		if(plen <= 0)return (long)plen;
		if(SockIsNetlink((int)fd) && mh.name && mh.namelen){
			ksockaddr_nl_t snl; memset(&snl, 0, sizeof(snl));
			snl.nl_family = AF_NETLINK; snl.nl_groups = 1;
			uint32_t w = mh.namelen < (uint32_t)sizeof(snl) ? mh.namelen : (uint32_t)sizeof(snl);
			if(copy_to_user(mh.name, &snl, (unsigned long)w))return -EFAULT;
			uint32_t nl_len = (uint32_t)sizeof(snl);
			if(copy_to_user((char*)msg + 8, &nl_len, sizeof(nl_len)))return -EFAULT;
		}
		if(mh.control){
			uint64_t z = 0;
			if(copy_to_user((char*)msg + 40, &z, sizeof(z)))return -EFAULT;
		}
		uint32_t fo = 0;
		if(copy_to_user((char*)msg + 48, &fo, sizeof(fo)))return -EFAULT;
		return (long)plen;
	}
	if(!mh.iov || mh.iovlen == 0)return 0;
	if(mh.iovlen > SENDMSG_IOV_MAX)return -EMSGSIZE;
	char *ctl = NULL;
	uint64_t ctlcap = 0;
	if(mh.control && mh.controllen){
		ctlcap = mh.controllen > 512 ? 512 : mh.controllen;
		ctl = (char*)Pmm_MallocVirt(1);
		if(!ctl)return -ENOMEM;
		memset(ctl, 0, PAGE_SIZE);
	}
	//按各段iovec的总容量一次收取
	uint64_t cap = 0;
	for(uint64_t i = 0; i < mh.iovlen; i ++){
		struct { void *base; uint64_t len; } iov;
		if(copy_from_user(&iov, (char*)mh.iov + i * sizeof(iov), sizeof(iov))){
			if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
			return -EFAULT;
		}
		cap += iov.len;
		if(cap > SENDMSG_MAX_LEN)cap = SENDMSG_MAX_LEN;
	}
	if(!cap){
		if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
		return 0;
	}
	int pages = (int)((cap + PAGE_SIZE - 1) / PAGE_SIZE);
	char *kbuf = (char*)Pmm_MallocVirt(pages);
	if(!kbuf){
		if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
		return -ENOMEM;
	}
	uint64_t ctlout = 0;
	ksockaddr_un_t fname;
	memset(&fname, 0, sizeof(fname));
	int msgflags = 0;
	int64_t n = SockRecvMsg((int)fd, kbuf, cap, ctl, ctlcap, &ctlout, fname.sun_path, (int)(flags & MSG_DONTWAIT), &msgflags);
	if(n < 0){
		Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
		if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
		return (long)n;
	}
	//把收到的数据分散到各段iovec
	uint64_t off = 0;
	for(uint64_t i = 0; i < mh.iovlen && off < (uint64_t)n; i ++){
		struct { void *base; uint64_t len; } iov;
		if(copy_from_user(&iov, (char*)mh.iov + i * sizeof(iov), sizeof(iov))){
			Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
			if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
			return -EFAULT;
		}
		if(!iov.len)continue;
		uint64_t chunk = iov.len > (uint64_t)n - off ? (uint64_t)n - off : iov.len;
		if(copy_to_user(iov.base, kbuf + off, (unsigned long)chunk)){
			Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
			if(ctl)Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
			return -EFAULT;
		}
		off += chunk;
	}
	Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)kbuf), pages);
	if(ctl){
		if(ctlout && mh.control && copy_to_user(mh.control, ctl, (unsigned long)ctlout))return -EFAULT;
		Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ctl), 1);
	}
	//回填 controllen
	if(mh.control){
		uint64_t cl = ctlout;
		if(copy_to_user((char*)msg + 40, &cl, sizeof(cl)))return -EFAULT;
	}
	if(SockIsNetlink((int)fd)){
		ksockaddr_nl_t snl;
		memset(&snl, 0, sizeof(snl));
		snl.nl_family = AF_NETLINK;
		snl.nl_pid    = 0;
		snl.nl_groups = 1;
		uint32_t nl_len = (uint32_t)sizeof(snl);
		if(mh.name && mh.namelen){
			uint32_t w = mh.namelen < nl_len ? mh.namelen : nl_len;
			if(copy_to_user(mh.name, &snl, (unsigned long)w))return -EFAULT;
		}
		if(copy_to_user((char*)msg + 8, &nl_len, sizeof(nl_len)))return -EFAULT;
	}else{
		uint32_t namelen_out = 0;
		//AF_UNIX数据报才有来源路径
		if(fname.sun_path[0] && mh.name && mh.namelen){
			fname.sun_family = AF_UNIX;
			uint32_t full = (uint32_t)(sizeof(fname.sun_family) + strlen(fname.sun_path) + 1);
			uint32_t w = mh.namelen < full ? mh.namelen : full;
			if(copy_to_user(mh.name, &fname, (unsigned long)w))return -EFAULT;
			namelen_out = full;
		}
		if(copy_to_user((char*)msg + 8, &namelen_out, sizeof(namelen_out)))return -EFAULT;
	}
	uint32_t flags_out = (uint32_t)msgflags;
	if(copy_to_user((char*)msg + 48, &flags_out, sizeof(flags_out)))return -EFAULT;
	return (long)n;
}

/* 
 * int reboot(int magic,int magic2,int cmd, void *arg)
 * 重启/关机/挂起系统
 */
static long sys_reboot(long magic,long magic2,long cmd,long arg,long a5,long a6){
	(void)arg; (void)a5; (void)a6;
	//魔数校验
	if((uint32_t)magic != (uint32_t)LINUX_REBOOT_MAGIC1)return -EINVAL;
	uint32_t m2 = (uint32_t)magic2;
	if(m2 != (uint32_t)LINUX_REBOOT_MAGIC2 && m2 != (uint32_t)LINUX_REBOOT_MAGIC2A &&
	   m2 != (uint32_t)LINUX_REBOOT_MAGIC2B && m2 != (uint32_t)LINUX_REBOOT_MAGIC2C)return -EINVAL;
	switch((uint32_t)cmd){
		case (uint32_t)LINUX_REBOOT_CMD_CAD_OFF:
		case (uint32_t)LINUX_REBOOT_CMD_CAD_ON:
			return 0;
		//重启
		case (uint32_t)LINUX_REBOOT_CMD_RESTART:
			SYSTEM_Restart();
			break;
		//关机
		case (uint32_t)LINUX_REBOOT_CMD_POWER_OFF:
			SYSTEM_Shutdown();
			break;
		//停机
		case (uint32_t)LINUX_REBOOT_CMD_HALT:
			SYSTEM_Halt();
			break;
		default:
			return -EINVAL;
	}
	return 0;
}

//getrusage: 返回当前任务或已回收子进程的CPU时间
static long sys_getrusage(long who, long usage, long a3, long a4, long a5, long a6){
    (void)a3;(void)a4;(void)a5;(void)a6;
    int w = (int)who;
    if(w != 0 && w != -1 && w != 1)return -EINVAL;
    if(!usage)return -EFAULT;
    uint64_t ut = 0, st = 0;
    if(current_task){
        if(w == -1){ ut = current_task->cutime_us; st = current_task->cstime_us; }
        else{ ut = current_task->utime_us; st = current_task->stime_us; }
    }
    long ru[18];
    fill_rusage(ru, ut, st);
    if(copy_to_user((void*)usage, ru, sizeof(ru)))return -EFAULT;
    return 0;
}

//times:返回开机以来的滴答数与本任务/子进程CPU时间(单位10ms)
static long sys_times(long buf, long b, long c, long d, long e, long f){
    (void)b;(void)c;(void)d;(void)e;(void)f;
    if(buf){
        long tms[4] = {0,0,0,0};
        if(current_task){
            tms[0] = (long)(current_task->utime_us / 10000ULL);
            tms[1] = (long)(current_task->stime_us / 10000ULL);
            tms[2] = (long)(current_task->cutime_us / 10000ULL);
            tms[3] = (long)(current_task->cstime_us / 10000ULL);
        }
        if(copy_to_user((void*)buf, tms, sizeof(tms)))return -EFAULT;
    }
    return (long)SYSTEM_TimerTicks;
}

static long sys_getresuid(long r, long e, long s, long a4, long a5, long a6){
    (void)a4;(void)a5;(void)a6;
    if(!current_task)return -EPERM;
    uint32_t ru = current_task->cred.uid, eu = current_task->cred.euid, su = current_task->cred.suid;
    if(r && copy_to_user((void*)r, &ru, 4))return -EFAULT;
    if(e && copy_to_user((void*)e, &eu, 4))return -EFAULT;
    if(s && copy_to_user((void*)s, &su, 4))return -EFAULT;
    return 0;
}

static long sys_getresgid(long r, long e, long s, long a4, long a5, long a6){
    (void)a4;(void)a5;(void)a6;
    if(!current_task)return -EPERM;
    uint32_t rg = current_task->cred.gid, eg = current_task->cred.egid, sg = current_task->cred.sgid;
    if(r && copy_to_user((void*)r, &rg, 4))return -EFAULT;
    if(e && copy_to_user((void*)e, &eg, 4))return -EFAULT;
    if(s && copy_to_user((void*)s, &sg, 4))return -EFAULT;
    return 0;
}

void InitSyscall(void){
    //初始化系统调用表
	memset(syscall_table, 0, sizeof(syscall_table));
	syscall_table[SYS_READ]       = sys_read;
	syscall_table[SYS_WRITE]      = sys_write;
	syscall_table[SYS_PREAD64]    = sys_pread64;
	syscall_table[SYS_PWRITE64]   = sys_pwrite64;
	syscall_table[SYS_GETDENTS64] = sys_getdents64;
	syscall_table[SYS_OPEN]       = sys_open;
	syscall_table[SYS_CLOSE]      = sys_close;
	syscall_table[SYS_STAT]       = sys_newstat;
	syscall_table[SYS_LSTAT]      = sys_lstat;
	syscall_table[SYS_FSTAT]      = sys_newfstat;
	syscall_table[SYS_OPENAT]     = sys_openat;
	syscall_table[SYS_NEWFSTATAT] = sys_newfstatat;
	syscall_table[SYS_LSEEK]      = sys_lseek;
	syscall_table[SYS_ACCESS]     = sys_access;
	syscall_table[SYS_FACCESSAT]  = sys_faccessat;
	syscall_table[SYS_READLINK]   = sys_readlink;
	syscall_table[SYS_LINK]       = sys_link;
	syscall_table[SYS_SYMLINK]    = sys_symlink;
	syscall_table[SYS_LINKAT]     = sys_linkat;
	syscall_table[SYS_SYMLINKAT]  = sys_symlinkat;
	syscall_table[SYS_GETCWD]     = sys_getcwd;
	syscall_table[SYS_CHDIR]      = sys_chdir;
	syscall_table[SYS_FCHDIR]     = sys_fchdir;
	syscall_table[SYS_CHROOT]     = sys_chroot;
	syscall_table[SYS_IOCTL]      = sys_ioctl;
	syscall_table[SYS_PIPE]       = sys_pipe;
	syscall_table[SYS_PIPE2]      = sys_pipe2;
	syscall_table[SYS_DUP]        = sys_dup;
	syscall_table[SYS_DUP2]       = sys_dup2;
	syscall_table[SYS_DUP3]       = sys_dup3;
	syscall_table[SYS_READV]      = sys_readv;
	syscall_table[SYS_WRITEV]     = sys_writev;
	syscall_table[SYS_READLINKAT]      = sys_readlinkat;
	syscall_table[SYS_SET_ROBUST_LIST] = sys_set_robust_list;
	syscall_table[SYS_PRLIMIT64]       = sys_prlimit64;
	syscall_table[SYS_CAPGET]          = sys_capget;
	syscall_table[SYS_CAPSET]          = sys_capset;
	syscall_table[SYS_GETRLIMIT]       = sys_getrlimit;
	syscall_table[SYS_SETRLIMIT]       = sys_setrlimit;
	syscall_table[SYS_GETRUSAGE]       = sys_getrusage;
	syscall_table[SYS_TIMES]           = sys_times;
	syscall_table[SYS_GETPRIORITY]     = sys_getpriority;
	syscall_table[SYS_SETPRIORITY]     = sys_setpriority;
	syscall_table[SYS_GETRANDOM]       = sys_getrandom;
	syscall_table[SYS_GETTIMEOFDAY]    = sys_gettimeofday;
	syscall_table[SYS_TIME]            = sys_time;
	syscall_table[SYS_CLOCK_GETTIME]   = sys_clock_gettime;
	syscall_table[SYS_CLOCK_GETRES]    = sys_clock_getres;
	syscall_table[SYS_CLOCK_NANOSLEEP] = sys_clock_nanosleep;
	syscall_table[SYS_NANOSLEEP]  = sys_nanosleep;
	syscall_table[SYS_POLL]       = sys_poll;
	syscall_table[SYS_SELECT]     = sys_select;
	syscall_table[SYS_PSELECT6]   = sys_pselect6;
	syscall_table[SYS_EPOLL_WAIT]    = sys_epoll_wait;
	syscall_table[SYS_EPOLL_CTL]     = sys_epoll_ctl;
	syscall_table[SYS_EPOLL_PWAIT]   = sys_epoll_pwait;
	syscall_table[SYS_EPOLL_CREATE1] = sys_epoll_create1;
	syscall_table[SYS_EVENTFD2]      = sys_eventfd2;
	syscall_table[SYS_TIMERFD_CREATE]  = sys_timerfd_create;
	syscall_table[SYS_TIMERFD_SETTIME] = sys_timerfd_settime;
	syscall_table[SYS_TIMERFD_GETTIME] = sys_timerfd_gettime;
	syscall_table[SYS_SIGNALFD4]       = sys_signalfd4;
	syscall_table[SYS_PIDFD_OPEN]        = sys_pidfd_open;
	syscall_table[SYS_PIDFD_SEND_SIGNAL] = sys_pidfd_send_signal;
	syscall_table[SYS_INOTIFY_INIT1]     = sys_inotify_init1;
	syscall_table[SYS_INOTIFY_ADD_WATCH] = sys_inotify_add_watch;
	syscall_table[SYS_INOTIFY_RM_WATCH]  = sys_inotify_rm_watch;
	syscall_table[SYS_SOCKET]      = sys_socket;
	syscall_table[SYS_SOCKETPAIR]  = sys_socketpair;
	syscall_table[SYS_BIND]        = sys_bind;
	syscall_table[SYS_LISTEN]      = sys_listen;
	syscall_table[SYS_CONNECT]     = sys_connect;
	syscall_table[SYS_ACCEPT]      = sys_accept;
	syscall_table[SYS_ACCEPT4]     = sys_accept;
	syscall_table[SYS_SHUTDOWN]    = sys_shutdown;
	syscall_table[SYS_SENDTO]      = sys_sendto;
	syscall_table[SYS_RECVFROM]    = sys_recvfrom;
	syscall_table[SYS_SENDMSG]     = sys_sendmsg;
	syscall_table[SYS_RECVMSG]     = sys_recvmsg;
	syscall_table[SYS_GETSOCKNAME] = sys_getsockname;
	syscall_table[SYS_GETPEERNAME] = sys_getpeername;
	syscall_table[SYS_SETSOCKOPT]  = sys_setsockopt;
	syscall_table[SYS_GETSOCKOPT]  = sys_getsockopt;
	syscall_table[SYS_RT_SIGACTION]     = sys_rt_sigaction;
	syscall_table[SYS_RT_SIGPROCMASK]   = sys_rt_sigprocmask;
	syscall_table[SYS_RT_SIGRETURN]     = sys_rt_sigreturn;
	syscall_table[SYS_RT_SIGTIMEDWAIT]  = sys_rt_sigtimedwait;
	syscall_table[SYS_SETPGID]          = sys_setpgid;
	syscall_table[SYS_SETSID]           = sys_setsid;
	syscall_table[SYS_GETSID]           = sys_getsid;
	syscall_table[SYS_GETPGRP]          = sys_getpgrp;
	syscall_table[SYS_GETPGID]          = sys_getpgid;
	syscall_table[SYS_KILL]             = sys_kill;
	syscall_table[SYS_TKILL]            = sys_tkill;
	syscall_table[SYS_TGKILL]           = sys_tgkill;
	syscall_table[SYS_SIGALTSTACK]      = sys_sigaltstack;
	syscall_table[SYS_FCNTL]            = sys_fcntl;
	syscall_table[SYS_PRCTL]            = sys_prctl;
	syscall_table[SYS_PERSONALITY]      = sys_personality;
	syscall_table[SYS_GETTID]           = sys_gettid;
	syscall_table[SYS_SCHED_GETAFFINITY] = sys_sched_getaffinity;
	syscall_table[SYS_GETPID]     = sys_getpid;
	syscall_table[SYS_GETPPID]    = sys_getppid;
	syscall_table[SYS_GETUID]     = sys_getuid;
	syscall_table[SYS_SYSLOG]     = sys_syslog;
	syscall_table[SYS_GETGROUPS]  = sys_getgroups;
	syscall_table[SYS_SETGROUPS]  = sys_setgroups;
	syscall_table[SYS_GETEUID]    = sys_geteuid;
	syscall_table[SYS_GETGID]     = sys_getgid;
	syscall_table[SYS_GETEGID]    = sys_getegid;
	syscall_table[SYS_SETUID]     = sys_setuid;
	syscall_table[SYS_SETGID]     = sys_setgid;
	syscall_table[SYS_SETREUID]   = sys_setreuid;
	syscall_table[SYS_SETREGID]   = sys_setregid;
	syscall_table[SYS_SETRESUID]  = sys_setresuid;
	syscall_table[SYS_SETRESGID]  = sys_setresgid;
	syscall_table[SYS_CLONE]      = sys_clone;
	syscall_table[SYS_FORK]       = sys_fork;
	syscall_table[SYS_VFORK]      = sys_vfork;
	syscall_table[SYS_EXECVE]     = sys_execve;
	syscall_table[SYS_EXECVEAT]   = sys_execveat;
	syscall_table[SYS_EXIT]       = sys_exit;
	syscall_table[SYS_WAIT4]      = sys_waitpid;
	syscall_table[SYS_WAITID]     = sys_waitid;
	syscall_table[SYS_PTRACE]     = sys_ptrace;
	syscall_table[SYS_PAUSE]      = sys_pause;
	syscall_table[SYS_CLOSE_RANGE]= sys_close_range;
	syscall_table[SYS_OPENAT2]    = sys_openat2;
	syscall_table[SYS_EXIT_GROUP] = sys_exit_group;
	syscall_table[SYS_MOUNT]      = sys_mount;
	syscall_table[SYS_VHANGUP]    = sys_vhangup;
	syscall_table[SYS_UMOUNT2]    = sys_umount2;
	syscall_table[SYS_MOUNT_SETATTR] = sys_mount_setattr;
	syscall_table[SYS_MKDIR]      = sys_mkdir;
	syscall_table[SYS_MKDIRAT]    = sys_mkdirat;
	syscall_table[SYS_RMDIR]      = sys_rmdir;
	syscall_table[SYS_TRUNCATE]   = sys_truncate;
	syscall_table[SYS_FTRUNCATE]  = sys_ftruncate;
	syscall_table[SYS_FSYNC]      = sys_fsync;
	syscall_table[SYS_STATFS]     = sys_statfs;
	syscall_table[SYS_FSTATFS]    = sys_fstatfs;
	syscall_table[SYS_FDATASYNC]  = sys_fsync;
	syscall_table[SYS_SYNC]       = sys_sync;
	syscall_table[SYS_CHMOD]      = sys_chmod;
	syscall_table[SYS_FCHMOD]     = sys_fchmod;
	syscall_table[SYS_FCHMODAT]   = sys_fchmodat;
	syscall_table[SYS_CHOWN]      = sys_chown;
	syscall_table[SYS_FCHOWN]     = sys_fchown;
	syscall_table[SYS_LCHOWN]     = sys_lchown;
	syscall_table[SYS_FCHOWNAT]   = sys_fchownat;
	syscall_table[SYS_MKNOD]      = sys_mknod;
	syscall_table[SYS_MKNODAT]    = sys_mknodat;
	syscall_table[SYS_UMASK]      = sys_umask;
	syscall_table[SYS_UNLINK]     = sys_unlink;
	syscall_table[SYS_UNLINKAT]   = sys_unlinkat;
	syscall_table[SYS_RENAME]     = sys_rename;
	syscall_table[SYS_RENAMEAT]   = sys_renameat;
	syscall_table[SYS_RENAMEAT2]  = sys_renameat2;
	syscall_table[SYS_UTIMENSAT]  = sys_utimensat;
	syscall_table[SYS_STATX]      = sys_statx;
	syscall_table[SYS_BRK]        = sys_brk;
	syscall_table[SYS_ARCH_PRCTL] = sys_arch_prctl;
	syscall_table[SYS_FUTEX]            = sys_futex;
	syscall_table[SYS_SET_TID_ADDRESS]  = sys_set_tid_address;
	syscall_table[SYS_MMAP]       = sys_mmap;
	syscall_table[SYS_MUNMAP]     = sys_munmap;
	syscall_table[SYS_MPROTECT]   = sys_mprotect;
	syscall_table[SYS_MSYNC]      = sys_msync;
	syscall_table[SYS_UNAME]	  = sys_uname;
	syscall_table[SYS_SYSINFO]        = sys_sysinfo;
	syscall_table[SYS_SETHOSTNAME]    = sys_sethostname;
	syscall_table[SYS_SETDOMAINNAME]  = sys_setdomainname;
	syscall_table[SYS_MEMFD_CREATE]   = sys_memfd_create;
	syscall_table[SYS_REBOOT]	  = sys_reboot;
	syscall_table[SYS_GETRESUID] = sys_getresuid;
	syscall_table[SYS_GETRESGID] = sys_getresgid;
	syscall_table[SYS_SETFSUID]  = sys_setfsuid;
	syscall_table[SYS_SETFSGID]  = sys_setfsgid;
	syscall_table[SYS_PPOLL] = sys_ppoll;
	syscall_table[SYS_MADVISE] = sys_noop_ok;
	syscall_table[SYS_RT_TGSIGQUEUEINFO] = sys_tgkill;
	syscall_table[SYS_FALLOCATE] = sys_fallocate;
	syscall_table[SYS_GETXATTR] = sys_xattr_nodata;
	syscall_table[SYS_LGETXATTR] = sys_xattr_nodata;
	syscall_table[SYS_FGETXATTR] = sys_xattr_nodata;
	syscall_table[SYS_LISTXATTR] = sys_xattr_empty;
	syscall_table[SYS_LLISTXATTR] = sys_xattr_empty;
	syscall_table[SYS_FSETXATTR] = sys_xattr_unsupported;
	syscall_table[SYS_LREMOVEXATTR] = sys_xattr_unsupported;
	syscall_table[SYS_FREMOVEXATTR] = sys_xattr_unsupported;
	syscall_table[SYS_MEMBARRIER] = sys_noop_ok;
	syscall_table[SYS_ALARM] = sys_alarm;
	syscall_table[SYS_SCHED_GET_PRIORITY_MAX] = sys_sched_prio_bound;
	syscall_table[SYS_SCHED_GET_PRIORITY_MIN] = sys_sched_prio_bound;
	syscall_table[SYS_SETTIMEOFDAY] = sys_settimeofday;
	syscall_table[SYS_FLISTXATTR] = sys_flistxattr;
	syscall_table[SYS_SETXATTR] = sys_xattr_unsupported;
	syscall_table[SYS_REMOVEXATTR] = sys_xattr_unsupported;
	syscall_table[SYS_FLOCK] = sys_flock;
	syscall_table[SYS_MINCORE] = sys_mincore;
	syscall_table[SYS_UNSHARE] = sys_unshare;
	syscall_table[SYS_SETNS] = sys_setns;
	syscall_table[SYS_FACCESSAT2] = sys_faccessat2;
	syscall_table[SYS_FCHMODAT2] = sys_fchmodat2;
	syscall_table[SYS_EPOLL_PWAIT2] = sys_epoll_pwait2;
	syscall_table[SYS_FADVISE64] = sys_noop_ok;
	syscall_table[SYS_SYNC_FILE_RANGE] = sys_noop_ok;
	syscall_table[SYS_NAME_TO_HANDLE_AT] = sys_xattr_unsupported;
	syscall_table[SYS_SPLICE] = sys_xattr_unsupported;
	syscall_table[SYS_TEE] = sys_xattr_unsupported;
	syscall_table[SYS_VMSPLICE] = sys_xattr_unsupported;
	syscall_table[SYS_COPY_FILE_RANGE] = sys_xattr_unsupported;
	syscall_table[SYS_SENDFILE] = sys_xattr_unsupported;
	syscall_table[SYS_BPF] = sys_xattr_unsupported;
	//启用SYSCALL/SYSRET
	{
		uint64_t efer = rdmsr(IA32_EFER) | (1ULL << 0);//SCE
		uint32_t eax, ebx, ecx, edx;
		__asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000001));
		if (edx & (1U << 20)) {
			efer |= (1ULL << 11);//CPU支持NX则启用NXE
			cpu_nx_enabled = 1;
		}
		wrmsr(IA32_EFER, efer);
	}
	wrmsr(IA32_STAR, ((uint64_t)__USER32_CS << 48) | ((uint64_t)__KERNEL_CS << 32));//设置段选择子
	wrmsr(IA32_LSTAR, (uint64_t)syscall_entry);//入口RIP
	wrmsr(IA32_FMASK, 0x700);//进入内核时清除TF|IF|DF
	printk(PRINTK_INFO"Syscalls ready");
}
