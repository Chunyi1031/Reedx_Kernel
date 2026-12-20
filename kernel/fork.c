// SPDX-License-Identifier: GPL-2.0-only
/**
 * kernel/fork.c
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#include <fork.h>
#include <task.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <idt.h>
#include <klib.h>
#include <print.h>
#include <pipe.h>
#include <vfs.h>
#include <signals.h>
#include <anon.h>
#include <irq.h>

//clone(2)标志位
#define CLONE_SETTLS 0x00080000
#define CLONE_VFORK  0x00004000
#define CLONE_PIDFD  0x00001000
#define CLONE_FILES           0x00000400
#define CLONE_VM              0x00000100
#define CLONE_THREAD          0x00010000
#define CLONE_PARENT_SETTID   0x00100000
#define CLONE_CHILD_CLEARTID  0x00200000

__attribute__((naked))
void fork_trampoline(void){
	__asm__ volatile(
		"xorq %rax, %rax\n\t"//子进程返回 0
		"movq (%rsp), %rcx\n\t"//用户RIP
		"movq 8(%rsp), %r11\n\t"//用户RFLAGS
		"movq 16(%rsp), %rsp\n\t"//用户RSP
		"sysretq\n\t"
	);
}

//执行fork
pid_t do_fork_ex(uint64_t flags, uintptr_t child_stack, uintptr_t ptid, uintptr_t ctid, uint64_t tls){
	if (!current_task || !current_task->mm) return -1;
	task_struct *parent = current_task;
	_Bool share_vm  = (flags & CLONE_VM) != 0;
	_Bool as_thread = (flags & CLONE_THREAD) != 0;
	//COW复制地址空间
	mm_struct *child_mm = share_vm ? parent->mm : vmm_clone_address_space(parent->mm);
	if (!child_mm) return -1;
	if (share_vm) mmget_users(child_mm);
	//分配子task_struct与内核栈
	task_struct *child = (task_struct*)Pmm_MallocVirt(TASK_STRUCT_PAGES);
	void *stack = Pmm_MallocVirt(TASK_KERNEL_STACK_PAGES);
	if (!child || !stack) {
		if (child) Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)child), TASK_STRUCT_PAGES);
		if (stack) Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)stack), TASK_KERNEL_STACK_PAGES);
		if (share_vm) mmput(child_mm); else vmm_destroy_address_space(child_mm);
		return -1;
	}
	memset(child, 0, TASK_STRUCT_PAGES * 4096);
	if(flags & CLONE_FILES){
		child->files = parent->files;
		FdTableGet(child->files);
	}else{
		child->files = FdTableCopy(parent->files);
		if(!child->files){
			Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)child), TASK_STRUCT_PAGES);
			Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)stack), TASK_KERNEL_STACK_PAGES);
			if (share_vm) mmput(child_mm); else vmm_destroy_address_space(child_mm);
			return -1;
		}
	}
	TaskFpuReset(child);
	memset(stack, 0, TASK_KERNEL_STACK_PAGES * 4096);
	cli();
	//拷贝父进程当前内核栈帧到子栈对应位置
	uintptr_t cur_rsp;
	__asm__ volatile("movq %%rsp, %0" : "=r"(cur_rsp));
	uintptr_t parent_top = user_kernel_stack_top;
	uintptr_t child_top = (uintptr_t)stack + TASK_KERNEL_STACK_PAGES * 4096;
	memcpy((void*)(child_top - (parent_top - cur_rsp)), (void*)cur_rsp, parent_top - cur_rsp);
	//构造子进程首次调度的伪帧
	uint64_t *f = (uint64_t*)(child_top - 160);
	uint64_t *p = (uint64_t*)(parent_top - 128);
	f[0]  = p[0];//r15
	f[1]  = p[1];//r14
	f[2]  = p[2];//r13
	f[3]  = p[3];//r12
	f[4]  = p[4];//r11
	f[5]  = p[5];//r10
	f[6]  = p[6];//r9
	f[7]  = p[7];//r8
	f[8]  = p[9];//rdi
	f[9]  = p[10];//rsi
	f[10] = p[8];//rbp
	f[11] = p[13];//rbx
	f[12] = p[11];//rdx
	f[13] = p[12];//rcx
	f[14] = 0;//rax子进程返回值
	f[15] = 0x202;//popfq用rflags
	f[16] = (uint64_t)fork_trampoline;//ret目标
	f[17] = p[12];//用户RIP
	f[18] = p[4];//用户RFLAGS
	f[19] = child_stack ? child_stack : p[15];//用户RSP
	child->context.rsp = (uint64_t)f;
	//初始化子任务并加入就绪队列
	child->pid = AllocPid();
	child->tgid = as_thread ? parent->tgid : child->pid;
	child->state = TASK_READY;
	child->parent = as_thread ? 0 : parent->pid;//线程不参与父进程的waitpid
	if((flags & CLONE_CHILD_CLEARTID) && ctid)child->clear_child_tid = (int*)ctid;//记录线程退出的futex地址
	//子任务不继承跟踪/停止状态
	child->ptracer = 0;
	child->ptrace_opts = 0;
	child->ptrace_stopped = 0;
	child->ptrace_reported = 0;
	child->ptrace_stop_sig = 0;
	child->ptrace_sycall = 0;
	child->ptrace_sig = 0;
	child->ptrace_event = 0;
	child->ptrace_insys = 0;
	child->job_stopped = 0;
	child->job_stop_sig = 0;
	child->job_reported = 0;
	child->exit_code = 0;
	waitq_init(&child->child_wq);
	child->mm = child_mm;
	child->kernel_stack = stack;
	child->stack_size = TASK_KERNEL_STACK_PAGES * 4096;
	strcpy(child->name, parent->name);
	memcpy(child->cmdline, parent->cmdline, sizeof(child->cmdline));
	child->cmdline_len = parent->cmdline_len;
	child->fs_base = tls ? tls : parent->fs_base;//TLS的FS段基址
	CredCopy(&child->cred, &parent->cred);//子进程继承父进程的身份
	child->no_new_privs = parent->no_new_privs;
	//继承当前工作目录
	child->fs_cwd = parent->fs_cwd;
	if(child->fs_cwd.dentry)dget(child->fs_cwd.dentry);
	//继承根目录
	child->fs_root = parent->fs_root;
	if(child->fs_root.dentry)dget(child->fs_root.dentry);
	//继承挂载命名空间
	child->fs_mntns = parent->fs_mntns;
	if(child->fs_mntns)MntNsGet(child->fs_mntns);
	memcpy(child->cg_path, parent->cg_path, sizeof(child->cg_path));//继承父进程的cgroup归属
	SignalForkCopy(child, parent);//复制信号动作表
	//写回子进程tid
	if((flags & CLONE_PARENT_SETTID) && ptid){
		int32_t tid = child->pid;
		copy_to_user((void*)ptid, &tid, sizeof(tid));
	}
	if(flags & CLONE_VFORK){
		child->vfork_parent = parent->pid;
		parent->vfork_waiting = 1;
	}
	TaskListAdd(child);
	sti();
	return child->pid;
}

//普通fork
pid_t do_fork(void){
	return do_fork_ex(0, 0, 0, 0, 0);
}

long sys_fork(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if (!current_task || !current_task->mm) return -ENOSYS;//检查当前任务是否存在或为内核任务
	pid_t pid = do_fork();//执行fork
	return pid < 0 ? -EAGAIN : (long)pid;
}
long sys_vfork(long a, long b, long c, long a4, long a5, long a6){
	(void)a; (void)b; (void)c; (void)a4; (void)a5; (void)a6;
	if(!current_task || !current_task->mm)return -ENOSYS;
	task_struct *parent = current_task;
	parent->vfork_waiting = 1;
	pid_t pid = do_fork();
	if(pid < 0){
		parent->vfork_waiting = 0;
		return -EAGAIN;
	}
	task_struct *child = TaskFind(pid);
	if(child)child->vfork_parent = parent->pid;
	while(parent->vfork_waiting){
		if(parent->sigpending & (1ULL << SIGKILL))UserTaskExit(128 + SIGKILL);//不能卡在内核里
		sleep_on(&parent->child_wq);
	}
	return (long)pid;
}

//clone(2)
long sys_clone(long flags, long child_stack, long ptid, long ctid, long tls, long a6){
	(void)a6;
	if(!current_task || !current_task->mm)return -ENOSYS;
	task_struct *self = current_task;
	uint64_t newtls = (flags & CLONE_SETTLS) ? (uint64_t)tls : 0;
	pid_t pid = do_fork_ex((uint64_t)flags, (uintptr_t)child_stack, (uintptr_t)ptid, (uintptr_t)ctid, newtls);
	if(pid < 0){
		if(flags & CLONE_VFORK)self->vfork_waiting = 0;
		return -EAGAIN;
	}
	//子进程还在用它自己的栈，父进程等它 exec/退出
	if(flags & CLONE_VFORK)
		while(self->vfork_waiting){
			if(self->sigpending & (1ULL << SIGKILL))UserTaskExit(128 + SIGKILL);//不能卡在内核里
			sleep_on(&self->child_wq);
		}
	if(flags & CLONE_PIDFD){
		int pfd = AnonPidFdOpen((long)pid, 0);
		if(pfd < 0)return -EAGAIN;
		int32_t v = (int32_t)pfd;
		if(copy_to_user((void*)ptid, &v, sizeof(v))){
			//写不进去就把这个fd收回
			fs_file_t *ff = &current_task->files[pfd];
			if(ff->anon)AnonPut(ff->anon);
			ff->anon    = NULL;
			ff->pipe    = NULL;
			ff->inode   = NULL;
			ff->dentry  = NULL;
			ff->mnt     = NULL;
			ff->f       = NULL;
			ff->flags   = 0;
			ff->tty_mark = false;
			ff->used    = false;
			return -EFAULT;
		}
	}
	return (long)pid;
}
