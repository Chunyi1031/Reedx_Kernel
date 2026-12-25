// SPDX-License-Identifier: GPL-2.0-only
/**
 * kernel/ptrace.c
 *
 * Copyright (C) 2026 Liu Chunyi
 */
#include <ptrace.h>
#include <task.h>
#include <signals.h>
#include <syscalls.h>
#include <kstring.h>
#include <print.h>
#include <mm/pmm.h>
#include <mm/pgtables.h>
#include <mm/vmm.h>
#include <poll.h>

//syscall入口压栈的寄存器帧
#define PT_FRAME    ((uint64_t*)(user_kernel_stack_top - 128))
#define PT_RIP      12
#define PT_RSP      15

//x86_64用户寄存器结构
struct pt_regs64 {
    uint64_t r15,r14,r13,r12,rbp,rbx,r11,r10,r9,r8;
    uint64_t rax,rcx,rdx,rsi,rdi,orig_rax,rip,cs,eflags,rsp,ss;
    uint64_t fs_base,gs_base,ds,es,fs,gs;
};

//用户态iovec
struct pt_iovec {
    uint64_t base;
    uint64_t len;
};

//让当前任务停在停止点,直到tracer恢复
static void ptrace_stop_current(int event, int stopsig){
    task_struct *t = current_task;
    task_struct *tr;
    if(!t || !t->ptracer)return;
    tr = TaskFind(t->ptracer);
    if(!tr)return;
    t->ptrace_stopped = 1;
    t->ptrace_reported = 0;
    t->ptrace_event = event;
    t->ptrace_stop_sig = stopsig;
    t->wait_node.prev = NULL;
    t->wait_node.next = NULL;
    SignalSend(tr, SIGCHLD, 1, t->pid, 0);
    while(t->ptrace_stopped){
        t->state = TASK_BLOCKED;
        //设阻塞状态前已被恢复
        if(!t->ptrace_stopped){
            t->state = TASK_RUNNING;
            break;
        }
        schedule();
    }
    t->state = TASK_RUNNING;
    if(t->ptrace_sig){
        int s = t->ptrace_sig;
        t->ptrace_sig = 0;
        SignalSend(t, s, 1, t->ptracer, 0);
    }
}

static void ptrace_pending_stop(void){
    task_struct *t = current_task;
    if(!t || !t->ptracer || !t->ptrace_stopped || t->ptrace_reported)return;
    task_struct *tr = TaskFind(t->ptracer);
    if(!tr)return;
    SignalSend(tr, SIGCHLD, 1, t->pid, 0);
    while(t->ptrace_stopped){
        t->state = TASK_BLOCKED;
        //设阻塞状态前已被恢复
        if(!t->ptrace_stopped){
            t->state = TASK_RUNNING;
            break;
        }
        schedule();
    }
    t->state = TASK_RUNNING;
}

void PtraceExecStop(void){
    task_struct *t = current_task;
    if(!t || !t->ptracer)return;
    //exec后暴露给tracer的是新程序入口状态
    t->ptrace_rip = PT_FRAME[PT_RIP];
    t->ptrace_rsp = PT_FRAME[PT_RSP];
    for(int i = 0;i < 6;i ++)t->ptrace_args[i] = 0;
    t->ptrace_rax = 0;
    if(t->ptrace_opts & PTRACE_O_TRACEEXEC){
        ptrace_stop_current(PTRACE_EVENT_EXEC, SIGTRAP);
    }else if(t->ptrace_sycall){
        t->ptrace_exec_trap = 1;
    }else{
        t->ptrace_insys = 0;
        ptrace_stop_current(0, SIGTRAP);
    }
}

void PtraceSyscallEntry(long nr, long a1, long a2, long a3, long a4, long a5, long a6){
    task_struct *t = current_task;
    if(!t || !t->ptracer)return;
    ptrace_pending_stop();//先处理attach/interrupt挂起的停止请求
    t->ptrace_nr = (uint64_t)nr;
    t->ptrace_args[0] = (uint64_t)a1;
    t->ptrace_args[1] = (uint64_t)a2;
    t->ptrace_args[2] = (uint64_t)a3;
    t->ptrace_args[3] = (uint64_t)a4;
    t->ptrace_args[4] = (uint64_t)a5;
    t->ptrace_args[5] = (uint64_t)a6;
    t->ptrace_rip = PT_FRAME[PT_RIP];
    t->ptrace_rsp = PT_FRAME[PT_RSP];
    t->ptrace_rax = 0;
    t->ptrace_insys = 1;
    t->ptrace_exec_trap = 0;
    if(t->ptracer && t->ptrace_sycall)ptrace_stop_current(PTRACE_EVENT_SYSCALL_ENTRY,(t->ptrace_opts & PTRACE_O_TRACESYSGOOD) ? PT_SIG_SYSCALL : 5);
}

void PtraceSyscallExit(long ret){
    task_struct *t = current_task;
    if(!t || !t->ptracer)return;
    ptrace_pending_stop();//先处理attach/interrupt挂起的停止请求
    if(!t->ptrace_insys)return;//execve换完地址空间后不再发出口停止
    t->ptrace_rax = (uint64_t)ret;
    t->ptrace_insys = 0;
    t->ptrace_rip = PT_FRAME[PT_RIP];
    t->ptrace_rsp = PT_FRAME[PT_RSP];
    if(t->ptracer && t->ptrace_sycall)ptrace_stop_current(PTRACE_EVENT_SYSCALL_EXIT,(t->ptrace_opts & PTRACE_O_TRACESYSGOOD) ? PT_SIG_SYSCALL : 5);
    if(t->ptrace_exec_trap){
        t->ptrace_exec_trap = 0;
        ptrace_stop_current(0, SIGTRAP);
    }
}

//按tracer查找它正在等报告的停止任务
struct task_struct *PtraceFindStopped(pid_t tracer, pid_t pid){
    task_struct *t;
    if(pid > 0){
        t = TaskFind(pid);
        if(t && t->ptracer == tracer && t->ptrace_stopped && !t->ptrace_reported)return t;
        return NULL;
    }
    for(int p = 1;p < 4096;p ++){
        t = TaskFind((pid_t)p);
        if(t && t->ptracer == tracer && t->ptrace_stopped && !t->ptrace_reported)return t;
    }
    return NULL;
}

//该tracer是否还有被跟踪的任务
_Bool PtraceHasTracee(pid_t tracer){
    for(int p = 1;p < 4096;p ++){
        task_struct *t = TaskFind((pid_t)p);
        if(t && t->ptracer == tracer)return true;
    }
    return false;
}

//把目标进程的缺页按VMA填入页表
static int ptrace_fault_page(task_struct *t, uintptr_t page, int write){
    mm_struct *mm = t->mm;
    vm_area_t *vma = find_vma(mm, page);
    if(!vma)return 1;
    if(write && !(vma->vm_flags & VM_WRITE))return 1;
    uint64_t flags = PTE_PRESENT | PTE_USER;
    //私有文件映射的读页优先映射共享文件页
    if(vma->vm_file && !(vma->vm_flags & VM_SHARED) && !write){
        uintptr_t spage = vmm_file_shared_page(vma, page);
        if(spage){
            flags |= PTE_SHARED_FILE;
            if(!(vma->vm_flags & VM_EXEC) && cpu_nx_enabled) flags |= PTE_NO_EXECUTE;
            if(vmm_map_user_page(mm, page, spage, flags) != 0){
                vmm_file_shared_unref(vma, page);
                return 1;
            }
            mm->rss ++;
            return 0;
        }
    }
    void *pa = Pmm_Malloc(1);
    if(!pa)return 1;
    memset((void*)PHYS_TO_VIRT((uintptr_t)pa), 0, PAGE_SIZE);
    if(vma->vm_file){
        if(vmm_file_fill_page(vma, page, (uintptr_t)pa) != 0){
            Pmm_Free(pa, 1);
            return 1;
        }
    }
    if(vma->vm_flags & VM_WRITE)flags |= PTE_WRITABLE;
    if(!(vma->vm_flags & VM_EXEC) && cpu_nx_enabled) flags |= PTE_NO_EXECUTE;
    if(vmm_map_user_page(mm, page, (uintptr_t)pa, flags) != 0){
        Pmm_Free(pa, 1);
        return 1;
    }
    mm->rss ++;
    return 0;
}

//把目标进程的COW/共享文件页复制成私有可写页
static int ptrace_break_page(task_struct *t, uintptr_t page, uint64_t *pte){
    mm_struct *mm = t->mm;
    vm_area_t *vma = find_vma(mm, page);
    if(!vma || !(vma->vm_flags & VM_WRITE))return 1;
    uint64_t entry = *pte;
    uintptr_t oldp = pte_get_paddr(entry);
    void *np = Pmm_Malloc(1);
    if(!np)return 1;
    memcpy((void*)PHYS_TO_VIRT((uintptr_t)np), (void*)PHYS_TO_VIRT(oldp), PAGE_SIZE);
    uint64_t nf = PTE_PRESENT | PTE_USER | PTE_WRITABLE;
    if(entry & PTE_NO_EXECUTE)nf |= PTE_NO_EXECUTE;
    *pte = (uintptr_t)np | nf;
    __asm__ volatile("invlpg (%0)" : : "r"(page) : "memory");
    if(entry & PTE_SHARED_FILE)vmm_file_shared_unref(vma, page);
    else Pmm_Free((void*)oldp, 1);
    return 0;
}

//按被跟踪进程的地址空间读写用户内存
static int ptrace_peer_rw(task_struct *t, uint64_t va, void *buf, uint64_t n, int write){
    mm_struct *mm = t->mm;
    uint8_t *p = (uint8_t*)buf;
    if(!mm || va >= USER_VADDR_MAX)return 1;
    while(n){
        uint64_t page = va & PAGE_MASK;
        uint64_t off = va - page;
        uint64_t chunk = PAGE_SIZE - off;
        uintptr_t *pte;
        void *kva;
        if(chunk > n)chunk = n;
        pte = (uintptr_t*)get_pte((uintptr_t)mm->pgd, page, 0, 0);
        if(!pte || !((*pte) & PTE_PRESENT)){
            if(ptrace_fault_page(t, page, write))return 1;
            pte = (uintptr_t*)get_pte((uintptr_t)mm->pgd, page, 0, 0);
            if(!pte || !((*pte) & PTE_PRESENT))return 1;
        }
        if(write && !((*pte) & PTE_WRITABLE)){
            if((*pte & (PTE_COW | PTE_SHARED_FILE)) == 0)return 1;
            if(ptrace_break_page(t, page, pte))return 1;
        }
        kva = (void*)PHYS_TO_VIRT((uintptr_t)((*pte & 0x000FFFFFFFFFF000ULL) + off));
        if(write)memcpy(kva, p, chunk);
        else     memcpy(p, kva, chunk);
        p += chunk;
        va += chunk;
        n  -= chunk;
    }
    return 0;
}

static void ptrace_fill_regs(const task_struct *t, struct pt_regs64 *r){
    memset(r, 0, sizeof(*r));
    r->orig_rax = t->ptrace_nr;
    r->rax      = t->ptrace_rax;
    r->rdi      = t->ptrace_args[0];
    r->rsi      = t->ptrace_args[1];
    r->rdx      = t->ptrace_args[2];
    r->r10      = t->ptrace_args[3];
    r->r8       = t->ptrace_args[4];
    r->r9       = t->ptrace_args[5];
    r->rip      = t->ptrace_rip;
    r->rsp      = t->ptrace_rsp;
    if((!r->rip || !r->rsp) && t->kernel_stack){
        uint64_t *f = (uint64_t*)((uintptr_t)t->kernel_stack + t->stack_size - 128);
        if(!r->rip)r->rip = f[12];
        if(!r->rsp)r->rsp = f[15];
    }
    r->cs       = 0x33;
    r->ss       = 0x2B;
    r->eflags   = 0x202;
}

//ptrace系统调用
long sys_ptrace(long request, long pid, long addr, long data, long a5, long a6){
    task_struct *t;
    (void)a5; (void)a6;
    if(!current_task || !current_task->mm)return -EPERM;
    if(request == PTRACE_TRACEME){
        if(current_task->ptracer)return -EPERM;
        current_task->ptracer = current_task->parent;
        return 0;
    }
    t = TaskFind((pid_t)pid);
    if(!t)return -ESRCH;
    if(t == current_task)return -EPERM;
    if(t->ptracer && t->ptracer != current_task->pid)return -EPERM;
    switch(request){
    case PTRACE_ATTACH:
    case PTRACE_SEIZE:
        t->ptracer = current_task->pid;
        if(request == PTRACE_SEIZE){
            t->ptrace_opts = (uint32_t)data;
        }
        t->ptrace_stopped  = 1;
        t->ptrace_reported = 0;
        t->ptrace_event    = PT_EVENT_STOP;
        t->ptrace_stop_sig = SIGTRAP;
        if(t->state == TASK_BLOCKED)TaskWake(t);
        PollWakeAll();
        return 0;
    case PTRACE_DETACH:
        t->ptracer = 0;
        t->ptrace_opts = 0;
        t->ptrace_sycall = 0;
        t->ptrace_stopped = 0;
        t->ptrace_sig = 0;
        t->job_stopped = 0;
        TaskWake(t);
        return 0;
    case PTRACE_INTERRUPT:
        t->ptrace_stopped = 1;
        t->ptrace_reported = 0;
        t->ptrace_event = PT_EVENT_STOP;
        t->ptrace_stop_sig = SIGTRAP;
        if(t->state == TASK_BLOCKED)TaskWake(t);
        PollWakeAll();
        return 0;
    case PTRACE_CONT:
        t->ptrace_sycall = 0;
        t->ptrace_sig = (int)data;
        t->ptrace_stopped = 0;
        t->job_stopped = 0;//恢复时也解除SIGSTOP类停止
        TaskWake(t);
        return 0;
    case PTRACE_SYSCALL:
        t->ptrace_sycall = 1;
        t->ptrace_sig = (int)data;
        t->ptrace_stopped = 0;
        t->job_stopped = 0;//恢复时也解除SIGSTOP类停止
        TaskWake(t);
        return 0;
    case PTRACE_SETOPTIONS:
        t->ptrace_opts = (uint32_t)data;
        return 0;
    case PTRACE_GETEVENTMSG:
        {
            uint64_t msg = (uint64_t)t->pid;
            if(copy_to_user((void*)data, &msg, sizeof(msg)))return -EFAULT;
            return 0;
        }
    case PTRACE_GETREGS:
        if(!t->ptrace_insys && !t->ptrace_stopped)return -ESRCH;
        {
            struct pt_regs64 r;
            ptrace_fill_regs(t, &r);
            if(copy_to_user((void*)data, &r, sizeof(r)))return -EFAULT;
        }
        return 0;
    case PTRACE_SETREGS:
        if(!t->ptrace_stopped)return -ESRCH;
        {
            struct pt_regs64 r;
            if(copy_from_user(&r, (const void*)data, sizeof(r)))return -EFAULT;
            t->ptrace_args[0] = r.rdi;
            t->ptrace_args[1] = r.rsi;
            t->ptrace_args[2] = r.rdx;
            t->ptrace_args[3] = r.r10;
            t->ptrace_args[4] = r.r8;
            t->ptrace_args[5] = r.r9;
            t->ptrace_nr     = r.orig_rax;
            t->ptrace_rax    = r.rax;
            t->ptrace_rip    = r.rip;
            t->ptrace_rsp    = r.rsp;
        }
        return 0;
    case PTRACE_GETREGSET:
    case PTRACE_SETREGSET:
        {
            struct pt_iovec iov;
            struct pt_regs64 r;
            uint64_t n;
            if(copy_from_user(&iov, (const void*)data, sizeof(iov)))return -EFAULT;
            if((int)addr != PT_NT_PRSTATUS)return -EINVAL;
            if(request == PTRACE_GETREGSET){
                ptrace_fill_regs(t, &r);
                n = iov.len < sizeof(r) ? iov.len : sizeof(r);
                if(n && copy_to_user((void*)iov.base, &r, n))return -EFAULT;
            }else{
                if(iov.len < sizeof(r))return -EINVAL;
                if(copy_from_user(&r, (const void*)iov.base, sizeof(r)))return -EFAULT;
                t->ptrace_args[0] = r.rdi;
                t->ptrace_args[1] = r.rsi;
                t->ptrace_args[2] = r.rdx;
                t->ptrace_args[3] = r.r10;
                t->ptrace_args[4] = r.r8;
                t->ptrace_args[5] = r.r9;
                t->ptrace_nr     = r.orig_rax;
                t->ptrace_rax    = r.rax;
                t->ptrace_rip    = r.rip;
                t->ptrace_rsp    = r.rsp;
                n = sizeof(r);
            }
            iov.len = n;
            if(copy_to_user((void*)data, &iov, sizeof(iov)))return -EFAULT;
        }
        return 0;
    case PTRACE_GET_SYSCALL_INFO:
        {
            ptrace_syscall_info_k_t info;
            uint64_t cap = (uint64_t)addr;
            uint64_t n, total;
            memset(&info, 0, sizeof(info));
            if(t->ptrace_event == PTRACE_EVENT_SYSCALL_ENTRY){
                info.op = 1;
                info.entry.nr = t->ptrace_nr;
                for(int i = 0;i < 6;i ++)info.entry.args[i] = t->ptrace_args[i];
                total = 24 + 8 + 48;
            }else if(t->ptrace_event == PTRACE_EVENT_SYSCALL_EXIT){
                info.op = 2;
                info.out.rval = (int64_t)t->ptrace_rax;
                info.out.is_error = (t->ptrace_rax > (uint64_t)-4096) ? 1 : 0;
                total = 24 + 8 + 1;
            }else{
                total = 24;
            }
            info.arch = 0xC000003EU;
            info.ip = t->ptrace_rip;
            info.sp = t->ptrace_rsp;
            if((!info.ip || !info.sp) && t->kernel_stack){
                uint64_t *f = (uint64_t*)((uintptr_t)t->kernel_stack + t->stack_size - 128);
                if(!info.ip)info.ip = f[12];
                if(!info.sp)info.sp = f[15];
            }
            n = cap < total ? cap : total;
            if(n && copy_to_user((void*)data, &info, n))return -EFAULT;
            return (long)n;
        }
    case PTRACE_PEEKTEXT:
    case PTRACE_PEEKDATA:
        {
            uint64_t v = 0;
            if(ptrace_peer_rw(t, (uint64_t)addr, &v, sizeof(v), 0))return -EIO;
            if(copy_to_user((void*)data, &v, sizeof(v)))return -EFAULT;
            return 0;
        }
    case PTRACE_POKETEXT:
    case PTRACE_POKEDATA:
        {
            uint64_t v = (uint64_t)data;
            if(ptrace_peer_rw(t, (uint64_t)addr, &v, sizeof(v), 1))return -EIO;
            return 0;
        }
    case PTRACE_KILL:
        SignalSend(t, SIGKILL, 1, current_task->pid, 0);
        return 0;
    default:
        return -EIO;
    }
}
