// SPDX-License-Identifier: GPL-2.0-only
/*
 * 由Hermes Agent + DeepSeek-V4-Pro生成
 *
 * kernel/desc/exceptions.c — 异常分发与注册
 * 
 * Copyright (C) 2026 Liu Chunyi
 */
#include <idt.h>
#include <serial.h>
#include <klib.h>
#include <print.h>
#include <signals.h>
#include <task.h>
#include <syscalls.h>
#include <mm/vmm.h>
#include <mm/pmm.h>
#include <mm/pgtables.h>

//用户态异常是否打印完整现场
#define USER_EXC_VERBOSE 0

volatile uint64_t pf_entry_cr2 = 0;

/* 异常名称表，与 INT_GATE_* 宏对应 */
static const char *const exception_names[] = {
	[0]  = "#DE Divide Error",
	[1]  = "#DB Debug",
	[2]  = "NMI Non-Maskable Interrupt",
	[3]  = "#BP Breakpoint",
	[4]  = "#OF Overflow",
	[5]  = "#BR Bound Range Exceeded",
	[6]  = "#UD Invalid Opcode",
	[7]  = "#NM Device Not Available",
	[8]  = "#DF Double Fault",
	[9]  = "Coprocessor Segment Overrun",
	[10] = "#TS Invalid TSS",
	[11] = "#NP Segment Not Present",
	[12] = "#SS Stack-Segment Fault",
	[13] = "#GP General Protection",
	[14] = "#PF Page Fault",
	[15] = "Reserved(15)",
	[16] = "#MF x87 FPU Error",
	[17] = "#AC Alignment Check",
	[18] = "#MC Machine Check",
	[19] = "#XM SIMD Exception",
	[20] = "#VE Virtualization Exception",
	[21] = "#CP Control Protection",
	[22] = "Reserved(22)",
	[23] = "Reserved(23)",
	[24] = "Reserved(24)",
	[25] = "Reserved(25)",
	[26] = "Reserved(26)",
	[27] = "Reserved(27)",
	[28] = "#HV Hypervisor Injection",
	[29] = "#VC VMM Communication",
	[30] = "#SX Security Exception",
	[31] = "Reserved(31)",
};

//按SIG_DFL语义终止出错进程
static void __attribute__((noreturn)) user_exception_exit(int sig){
	if(current_task && current_task->mm){
		current_task->sig_exit = sig;
		TaskKillGroup(current_task->tgid, current_task);//一个线程挂了整组都要退
		UserTaskExit(128 + sig);
	}
	TTY_Flush();
	SYSTEM_STOP();
}

//异常向量转默认信号
static int exc_to_signal(uint32_t vector){
	switch(vector){
	case INT_GATE_DE: return SIGFPE;
	case INT_GATE_MF: return SIGFPE;
	case INT_GATE_UD: return SIGILL;
	case INT_GATE_BP: return SIGTRAP;
	case INT_GATE_DB: return SIGTRAP;
	default:          return SIGSEGV;
	}
}

//读控制寄存器
static inline uint64_t read_cr0(void){ uint64_t v; __asm__ volatile("mov %%cr0,%0" : "=r"(v)); return v; }
static inline uint64_t read_cr2(void){ uint64_t v; __asm__ volatile("mov %%cr2,%0" : "=r"(v)); return v; }
static inline uint64_t read_cr3(void){ uint64_t v; __asm__ volatile("mov %%cr3,%0" : "=r"(v)); return v; }
static inline uint64_t read_cr4(void){ uint64_t v; __asm__ volatile("mov %%cr4,%0" : "=r"(v)); return v; }

//沿RBP链回溯内核栈上的返回地址
#define CRASH_KSTACK_BYTES 16384
static void panic_print(const char *fmt, ...);
static void dump_backtrace(uint64_t rbp){
        if(!current_task || !current_task->kernel_stack)return;
        uintptr_t base  = (uintptr_t)current_task->kernel_stack;
        uintptr_t limit = base + CRASH_KSTACK_BYTES;
        int n = 0;
        while(n < 12 && rbp >= base && rbp + 16 <= limit){
                uint64_t *fp  = (uint64_t*)rbp;
                uint64_t  ret = fp[1];//本帧的返回地址
                if(ret < 0xffff800000100000ULL || ret > 0xffff800100000000ULL)break;
                panic_print("bt%d=%p\n", n, (void*)ret);
                uint64_t next = fp[0];//上一层RBP
                if(next <= rbp)break;
                rbp = next;
                n ++;
        }
}

//崩溃信息同时打到屏幕和串口
static void panic_print(const char *fmt, ...){
        char buf[256];
        __builtin_va_list args;
        __builtin_va_start(args, fmt);
        vsprintf(buf, fmt, args);
        __builtin_va_end(args);
        TTY_Print(buf, CurrentConsoleStyle.TextColor);
}

//把整帧寄存器与控制寄存器打出来
static void dump_frame(const char *reason, const exc_frame_t *f){
        panic_print("\n==:( KERNEL CRASH: %s ):===\n", reason);
        panic_print("vector=%u errcode=%p\n", (unsigned)f->vector, (void*)f->errcode);
        panic_print("RAX=%p RBX=%p RCX=%p RDX=%p\n", (void*)f->rax, (void*)f->rbx, (void*)f->rcx, (void*)f->rdx);
        panic_print("RSI=%p RDI=%p RBP=%p RSP=%p\n", (void*)f->rsi, (void*)f->rdi, (void*)f->rbp, (void*)f->rsp);
        panic_print("R8 =%p R9 =%p R10=%p R11=%p\n", (void*)f->r8, (void*)f->r9, (void*)f->r10, (void*)f->r11);
        panic_print("R12=%p R13=%p R14=%p R15=%p\n", (void*)f->r12, (void*)f->r13, (void*)f->r14, (void*)f->r15);
        panic_print("RIP=%p CS=%p RFLAGS=%p SS=%p\n", (void*)f->rip, (void*)f->cs, (void*)f->rflags, (void*)f->ss);
        panic_print("CR0=%p CR2=%p CR3=%p CR4=%p\n", (void*)read_cr0(), (void*)read_cr2(), (void*)read_cr3(), (void*)read_cr4());
        if(current_task){
                panic_print("task: pid=%d name=%s kstack=%p\n",(int)current_task->pid, current_task->name, current_task->kernel_stack);
                panic_print("mm=%p brk=%p tid_addr=%p\n",(void*)current_task->mm, current_task->mm?(void*)current_task->mm->brk:NULL, (void*)current_task->clear_child_tid);
        }
        else panic_print("task: none\n");
        dump_backtrace(f->rbp);
}

//用户态异常现场报告
static void user_fault_report(const char *what, exc_frame_t *f, uint64_t error_code,_Bool have_cr2, uintptr_t cr2);

//异常公共分发函数
void exc_dispatch(exc_frame_t *f){
	uint32_t vector = (uint32_t)f->vector;
	uintptr_t rip   = (uintptr_t)f->rip;
	uint64_t cs     = f->cs;
	(void)rip;
	if (vector < NUM_EXCEPTION_VECTORS){
		if(vector == INT_GATE_NMI){
			static volatile uint64_t nmi_counter = 0;
			nmi_counter++;
			return;
		}
		if((cs & 3) == 3){
			if(vector == INT_GATE_BP || vector == INT_GATE_DB){
				SignalSend(current_task, SIGTRAP, 0, current_task->pid, 0);
				SignalDeliverFromIRQ((uint64_t*)f);//异常帧与IRQ帧同布局
				return;
			}
			//用户态异常
			user_fault_report(exception_names[vector], f, f->errcode, false, 0);
			user_exception_exit(exc_to_signal(vector));
		}
		print_error();
		dump_frame(exception_names[vector], f);
	}else{
		SerialWriteString(SERIAL_COM1,"Unknown exception");
		return;
	}
	DrawString("The machine needs to restart\n",SYSTEM_ScreenInfo.Width/2-145,SYSTEM_ScreenInfo.Height/2-8,COLOR_YELLOW);
	TTY_Flush();
	SYSTEM_STOP();
}

//缺页错误码位定义
#define PF_ERR_PRESENT  (1ULL << 0)//页已存在（保护违例）
#define PF_ERR_WRITE    (1ULL << 1)//写访问
#define PF_ERR_USER     (1ULL << 2)//用户态访问
#define PF_ERR_RSVD     (1ULL << 3)//保留位被置位
#define PF_ERR_EXEC     (1ULL << 4)//取指访问

//写时复制处理
static int do_wp_page(mm_struct *mm, uintptr_t fault_addr){
	if (!mm || !mm->pgd) return -1;
	uintptr_t vaddr = fault_addr & PAGE_MASK;
	//逐级定位并修复路径上的 COW/只读中间条目
	uint64_t *table = (uint64_t*)PHYS_TO_VIRT((uintptr_t)mm->pgd);
	int index = (int)PML4_INDEX(vaddr);
	uint64_t entry = table[index];
	if (!(entry & PTE_PRESENT) || (entry & PTE_HUGE)) return -1;
	if (entry & PTE_COW) table[index] = (entry & ~PTE_COW) | PTE_WRITABLE;
	table = (uint64_t*)PHYS_TO_VIRT(pte_get_paddr(table[index]));
	index = (int)PDPT_INDEX(vaddr);
	entry = table[index];
	if (!(entry & PTE_PRESENT) || (entry & PTE_HUGE)) return -1;
	if (entry & PTE_COW) table[index] = (entry & ~PTE_COW) | PTE_WRITABLE;
	table = (uint64_t*)PHYS_TO_VIRT(pte_get_paddr(table[index]));
	index = (int)PD_INDEX(vaddr);
	entry = table[index];
	if (!(entry & PTE_PRESENT) || (entry & PTE_HUGE)) return -1;
	if (entry & PTE_COW) table[index] = (entry & ~PTE_COW) | PTE_WRITABLE;
	table = (uint64_t*)PHYS_TO_VIRT(pte_get_paddr(table[index]));
	//叶子PTE
	index = (int)PT_INDEX(vaddr);
	uint64_t *pte = &table[index];
	entry = *pte;
	if (!(entry & PTE_PRESENT)) return -1;
	if (!(entry & PTE_COW)) return -1;//非COW页
	//分配新物理页并拷贝旧内容
	void *new_paddr = Pmm_Malloc(1);
	if (!new_paddr) return -1;
	memcpy((void*)PHYS_TO_VIRT((uintptr_t)new_paddr),(void*)PHYS_TO_VIRT(pte_get_paddr(entry)), PAGE_SIZE);
	//更新叶子PTE
	uint64_t new_pte = (uintptr_t)new_paddr | ((entry & 0xFFFULL) & ~PTE_COW) | PTE_WRITABLE;
	new_pte |= entry & PTE_NO_EXECUTE;
	*pte = new_pte;
	__asm__ volatile("invlpg (%0)" : : "r"(vaddr) : "memory");
	mm->rss++;//新页计入常驻集
	//解除当前mm对旧COW页的引用(仍有共享者时保留,归零才释放)
	Pmm_Free((void*)pte_get_paddr(entry),1);
	return 0;
}

static int do_wp_fix(mm_struct *mm, uintptr_t fault_addr){
	if(!mm || !mm->pgd)return -1;
	uintptr_t vaddr = fault_addr & PAGE_MASK;
	uint64_t *table = (uint64_t*)PHYS_TO_VIRT((uintptr_t)mm->pgd);
	for(int level = 0; level < 3; level ++){
		int index = (int)((vaddr >> (39 - level * 9)) & 0x1FF);
		uint64_t entry = table[index];
		if(!(entry & PTE_PRESENT) || (entry & PTE_HUGE))return -1;
		table = (uint64_t*)PHYS_TO_VIRT(pte_get_paddr(entry));
	}
	uint64_t *pte = &table[PT_INDEX(vaddr)];
	uint64_t entry = *pte;
	if(!(entry & PTE_PRESENT))return -1;
	if(entry & PTE_WRITABLE)return 1;
	if(entry & PTE_COW)return -1;
	*pte = (entry & ~PTE_COW) | PTE_WRITABLE;
	__asm__ volatile("invlpg (%0)" : : "r"(vaddr) : "memory");
	return 0;
}

static void user_fault_report(const char *what, exc_frame_t *f, uint64_t error_code,  _Bool have_cr2, uintptr_t cr2){
	uintptr_t rip = (uintptr_t)f->rip;
	int pid = current_task ? (int)current_task->pid : -1;
	const char *comm = (current_task && current_task->name[0]) ? current_task->name : "?";
#if USER_EXC_VERBOSE
	early_printk("\033[0;33m");//黄色标注异常现场
#endif
	if(have_cr2){
		printk(PRINTK_ERR"%s [USER] PID=%d(%s) ErrorCode=%X RIP=%p CR2=%p",what, pid, comm, (int)error_code, (void*)rip, (void*)cr2);
	}else{
		printk(PRINTK_ERR"%s [USER] PID=%d(%s) ErrorCode=%X RIP=%p\n",what, pid, comm, (int)error_code, (void*)rip);
	}
#if USER_EXC_VERBOSE
	if(have_cr2 && current_task && current_task->mm){
		mm_struct *mm = current_task->mm;
		vm_area_t *cv = find_vma(mm, cr2);
		uint64_t *fp = (uint64_t*)get_pte((uintptr_t)mm->pgd, cr2 & PAGE_MASK, 0, 0);
		uint64_t *rp = (uint64_t*)get_pte((uintptr_t)mm->pgd, rip & PAGE_MASK, 0, 0);
		uint64_t code = 0;
		if(rp && ((*rp) & PTE_PRESENT)){
			uint64_t pa = pte_get_paddr(*rp) + (rip & (PAGE_SIZE - 1));
			memcpy(&code, (void*)PHYS_TO_VIRT(pa), sizeof(code));
		}
		printk("  diag R12=%p RBX=%p R13=%p RSI=%p RDX=%p brk=[%p,%p) mh=%p vma=[%p,%p) fl=%lx pte=%p\n",
		       (void*)f->r12, (void*)f->rbx, (void*)f->r13, (void*)f->rsi, (void*)f->rdx,
		       (void*)mm->start_brk, (void*)mm->brk, (void*)mm->mmap_hint,
		       cv ? (void*)cv->vm_start : NULL, cv ? (void*)cv->vm_end : NULL,
		       cv ? (unsigned long)cv->vm_flags : 0UL, fp ? (void*)(*fp) : NULL);
		printk("  diag2 RAX=%p RCX=%p RDI=%p RSP=%p CR3=%p pgd=%p rip=%p code=%llx\n",
		       (void*)f->rax, (void*)f->rcx, (void*)f->rdi, (void*)f->rsp,
		       (void*)read_cr3(), (void*)mm->pgd, (void*)rip, (unsigned long long)code);
		printk("  diag3 entrycr2=%p nowcr2=%p cs=%p ss=%p\n",
		       (void*)pf_entry_cr2, (void*)read_cr2(), (void*)f->cs, (void*)f->ss);
	}
	{
		vm_area_t *rv = (current_task && current_task->mm) ? find_vma(current_task->mm, rip) : NULL;
		vm_area_t *cv = (have_cr2 && current_task && current_task->mm) ? find_vma(current_task->mm, cr2) : NULL;
		if(rv)printk("  rip[%p,%p) fl=%lx", (void*)rv->vm_start, (void*)rv->vm_end, (unsigned long)rv->vm_flags);
		else  printk("  rip none");
		if(have_cr2){
			if(cv)printk("  cr2[%p,%p) fl=%lx", (void*)cv->vm_start, (void*)cv->vm_end, (unsigned long)cv->vm_flags);
			else  printk("  cr2 none");
		}
	}
	early_printk("  RAX=%p RBX=%p RCX=%p RDX=%p RSI=%p RDI=%p RBP=%p\n",
	             (void*)f->rax, (void*)f->rbx, (void*)f->rcx, (void*)f->rdx,
	             (void*)f->rsi, (void*)f->rdi, (void*)f->rbp);
	early_printk("  R8=%p R9=%p R10=%p R11=%p R12=%p R13=%p R14=%p R15=%p\n",
	             (void*)f->r8, (void*)f->r9, (void*)f->r10, (void*)f->r11,
	             (void*)f->r12, (void*)f->r13, (void*)f->r14, (void*)f->r15);
	{
		uint64_t w = 0;
		if(copy_from_user(&w, (void*)rip, sizeof(w)) == 0)
			early_printk("  RIP[%p]=%llx\n", (void*)rip, (unsigned long long)w);
		if(current_task)
			early_printk("  sigpend=%llx sigmask=%llx insys=%d\n",
			             (unsigned long long)current_task->sigpending,
			             (unsigned long long)current_task->sigmask,
			             current_task->ptrace_insys);
	}
	if(rip >= 16){
		uint64_t w[3] = {0,0,0};
		if(copy_from_user(w, (void*)(rip - 16), sizeof(w)) == 0)
			early_printk("  RIP[-16..+8]=%llx %llx %llx\n",
			             (unsigned long long)w[0], (unsigned long long)w[1],
			             (unsigned long long)w[2]);
	}
	if(current_task && current_task->mm){
		mm_struct *mm = current_task->mm;
		early_printk("  mm code=[%p,%p) stack=%p vm=%llu\n",
		             (void*)mm->start_code, (void*)mm->end_code, (void*)mm->start_stack,
		             (unsigned long long)mm->total_vm);
	}
	early_printk("\033[0m");
#endif
}

void interrupt_PF(exc_frame_t *f){
	uint64_t fault_addr = read_cr2();
	uint64_t error_code = f->errcode;
	uint64_t *fault_pte = NULL;
	if(current_task && current_task->mm)
		fault_pte = (uint64_t*)get_pte((uintptr_t)current_task->mm->pgd, fault_addr & PAGE_MASK, 0, 0);
	_Bool pte_present = (fault_pte && ((*fault_pte) & PTE_PRESENT)) ? true : false;
	if(!(error_code & PF_ERR_PRESENT) && !(error_code & PF_ERR_RSVD) && pte_present && current_task){
		static int retry_pid = -1;
		static uintptr_t retry_va = 0;
		if(retry_pid != (int)current_task->pid || retry_va != (fault_addr & PAGE_MASK)){
			retry_pid = (int)current_task->pid;
			retry_va = fault_addr & PAGE_MASK;
			__asm__ volatile("invlpg (%0)" : : "r"(fault_addr) : "memory");
			return;
		}
	}
	//一次缺页只处理一次
	if (!pte_present && !(error_code & PF_ERR_RSVD)) {
		if (current_task && current_task->mm) {
			vm_area_t *vma = find_vma(current_task->mm, fault_addr);
			if (vma) {
				//权限检查
				if ((error_code & PF_ERR_WRITE) && !(vma->vm_flags & VM_WRITE)) goto pf_error;
				if ((error_code & PF_ERR_EXEC) && !(vma->vm_flags & VM_EXEC))goto pf_error;
				//构造页表项
				uintptr_t page_vaddr = fault_addr & PAGE_MASK;
				uint64_t flags = PTE_PRESENT | PTE_USER;
				//共享文件映射
				if (vma->vm_file && (vma->vm_flags & VM_SHARED)) {
					uintptr_t spage = vmm_file_shared_page(vma, page_vaddr);
					if (!spage) goto pf_error;
					flags |= PTE_SHARED_FILE;
					if (vma->vm_flags & VM_WRITE) flags |= PTE_WRITABLE;
					if (!(vma->vm_flags & VM_EXEC) && cpu_nx_enabled) flags |= PTE_NO_EXECUTE;
					if(vmm_map_user_page(current_task->mm,page_vaddr,spage,flags) != 0){
						vmm_file_shared_unref(vma,page_vaddr);
						goto pf_error;
					}
					current_task->mm->rss++;
					return;
				}
				if (vma->vm_file && !(vma->vm_flags & VM_SHARED) &&
				   !((error_code & PF_ERR_WRITE) && (vma->vm_flags & VM_WRITE))) {
					uintptr_t spage = vmm_file_shared_page(vma, page_vaddr);
					if (spage) {
						flags |= PTE_SHARED_FILE;
						if (!(vma->vm_flags & VM_EXEC) && cpu_nx_enabled) flags |= PTE_NO_EXECUTE;
						if (vmm_map_user_page(current_task->mm, page_vaddr, spage, flags) != 0) {
							vmm_file_shared_unref(vma, page_vaddr);
							goto pf_error;
						}
						current_task->mm->rss++;
						return;
					}
				}
				//分配物理页
				void *paddr = Pmm_Malloc(1);
				if (!paddr) goto pf_error;
				memset((void*)PHYS_TO_VIRT((uintptr_t)paddr), 0, PAGE_SIZE);
				if (vma->vm_file) {
					//私有文件映射,真正把文件里这一页读进来
					if(vmm_file_fill_page(vma, page_vaddr, (uintptr_t)paddr) != 0){
						Pmm_Free(paddr, 1);
						goto pf_error;
					}
				}
				if (vma->vm_flags & VM_WRITE) flags |= PTE_WRITABLE;
				if (!(vma->vm_flags & VM_EXEC) && cpu_nx_enabled) flags |= PTE_NO_EXECUTE;
				//映射（用户页表 CR3 下安全：页表遍历经高半，不用 get_pte/vmm_map_page）
				if (vmm_map_user_page(current_task->mm, page_vaddr, (uintptr_t)paddr, flags) != 0) {
					Pmm_Free(paddr, 1);
					goto pf_error;
				}
				current_task->mm->rss++;
				return;
			}
			//堆区: 只认[start_brk, brk), 且不越过mmap下限
			if(current_task->mm && (fault_addr >= current_task->mm->start_brk) &&
			   (fault_addr < current_task->mm->brk) && (fault_addr < USER_MMAP_BASE)){
				void *hp = Pmm_Malloc(1);
				if(!hp)goto pf_error;
				memset((void*)PHYS_TO_VIRT((uintptr_t)hp), 0, PAGE_SIZE);
				uint64_t hflags = PTE_PRESENT | PTE_USER | PTE_WRITABLE;
				if(vmm_map_user_page(current_task->mm, fault_addr & PAGE_MASK, (uintptr_t)hp, hflags) != 0){
					Pmm_Free(hp, 1);
					goto pf_error;
				}
				current_task->mm->rss++;
				return;
			}
		}
	}
	//写时复制
	if (pte_present && (error_code & PF_ERR_WRITE)) {
		if (current_task && current_task->mm && fault_addr < USER_VADDR_MAX) {
			vm_area_t *vma = find_vma(current_task->mm, fault_addr);
			_Bool cow_page = false;
			if(!vma && fault_addr >= current_task->mm->start_brk && fault_addr < current_task->mm->brk){
				if(do_wp_page(current_task->mm, fault_addr) == 0)return;
				if(do_wp_fix(current_task->mm, fault_addr) == 0)return;
			}
			if (vma && vma->vm_file && !(vma->vm_flags & VM_SHARED) && (vma->vm_flags & VM_WRITE)) {
				uintptr_t *spte = (uintptr_t*)get_pte((uintptr_t)current_task->mm->pgd, fault_addr & PAGE_MASK, 0, 0);
				if (spte && ((*spte) & PTE_PRESENT) && ((*spte) & PTE_SHARED_FILE)) {
					uintptr_t oldp = pte_get_paddr(*spte);
					void *np = Pmm_Malloc(1);
					if (!np) goto pf_error;
					memcpy((void*)PHYS_TO_VIRT((uintptr_t)np), (void*)PHYS_TO_VIRT(oldp), PAGE_SIZE);
					uint64_t nf = PTE_PRESENT | PTE_USER | PTE_WRITABLE;
					if (!(vma->vm_flags & VM_EXEC) && cpu_nx_enabled) nf |= PTE_NO_EXECUTE;
					*spte = (uintptr_t)np | nf;
					__asm__ volatile("invlpg (%0)" : : "r"(fault_addr & PAGE_MASK) : "memory");
					vmm_file_shared_unref(vma, fault_addr & PAGE_MASK);
					return;
				}
			}
			if (vma) {
				uintptr_t *cow_pte = (uintptr_t*)get_pte((uintptr_t)current_task->mm->pgd, fault_addr & PAGE_MASK, 0, 0);
				if (cow_pte && ((*cow_pte) & PTE_PRESENT) && ((*cow_pte) & PTE_COW)) cow_page = true;
				//私有文件映射的只读页
				if (cow_pte && ((*cow_pte) & PTE_PRESENT) && !((*cow_pte) & PTE_WRITABLE) &&
				   !((*cow_pte) & PTE_COW) && vma->vm_file && !(vma->vm_flags & VM_SHARED)){
					*cow_pte |= PTE_COW;
					cow_page = true;
				}
			}
			if (vma && ((vma->vm_flags & VM_WRITE) || cow_page)) {
				if (do_wp_page(current_task->mm, fault_addr) == 0)return;
				int fix = do_wp_fix(current_task->mm, fault_addr);
				if (fix == 0)return;
				if (fix == 1) {
					static int flush_pid = -1;
					static uintptr_t flush_va = 0;
					if (flush_pid != (int)current_task->pid || flush_va != (fault_addr & PAGE_MASK)) {
						flush_pid = (int)current_task->pid;
						flush_va = fault_addr & PAGE_MASK;
						set_cr3(get_cr3());
						return;
					}
				}
			}
		}
	}
pf_error:
	//用户态缺页,或内核态访问用户地址，杀进程
	if((error_code & PF_ERR_USER) ||
	   (fault_addr < USER_VADDR_MAX && fault_addr >= PAGE_SIZE && current_task && current_task->mm)){
		user_fault_report(exception_names[INT_GATE_PF], f, error_code, true, fault_addr);
		user_exception_exit(SIGSEGV);
	}
	print_error();
	dump_frame(exception_names[INT_GATE_PF], f);
	TTY_Print(error_code & PF_ERR_USER ? "[USER]" : "[SUPER]", error_code & PF_ERR_USER ? COLOR_YELLOW : COLOR_CYAN);
	TTY_Print(error_code & PF_ERR_WRITE ? "[WRITE]" : "[READ]", COLOR_YELLOW);
	TTY_Print(error_code & PF_ERR_EXEC ? "[EXEC]" : "", COLOR_YELLOW);
	TTY_Print(error_code & PF_ERR_PRESENT ? "[PRESENT]" : "[NOT PRESENT]", COLOR_YELLOW);
	TTY_Print(error_code & PF_ERR_RSVD ? "[RESERVED]" : "", COLOR_YELLOW);
	TTY_PrintChar('\n',0);
	DrawString("The machine needs to restart\n",SYSTEM_ScreenInfo.Width/2-145,SYSTEM_ScreenInfo.Height/2-8,COLOR_YELLOW);
	TTY_Flush();
	SYSTEM_STOP();
}

//#GP容忍探测:x2APIC等MSR能力探针使用。
volatile uintptr_t gp_recover_ip = 0;
volatile uint64_t gp_probe_active = 0;

void interrupt_GP(exc_frame_t *f){
	uint64_t error_code = f->errcode;
	uint64_t cs         = f->cs;
	if(gp_probe_active && gp_recover_ip){
		gp_probe_active = 0;
		return;
	}
	//用户态#GP
	if((cs & 3) == 3){
		user_fault_report(exception_names[INT_GATE_GP], f, error_code, false, 0);
		user_exception_exit(SIGSEGV);
	}
	printk(PRINTK_EMERG":( #GP");
	dump_frame(exception_names[INT_GATE_GP], f);
	DrawString("The machine needs to restart\n",SYSTEM_ScreenInfo.Width/2-145,SYSTEM_ScreenInfo.Height/2-8,COLOR_YELLOW);
	TTY_Flush();
	SYSTEM_STOP();
}

void setup_exceptions(void){
	for (int i = 0; i < NUM_EXCEPTION_VECTORS; i++)set_trap_gate(i, exc_entries_start + i * 16);
	set_trap_gate(INT_GATE_GP,int_13_handler);
	set_intr_gate(INT_GATE_PF,int_14_handler);
    set_trap_gate_ist(INT_GATE_DF, exc_entries_start + INT_GATE_DF * 16, DF_IST);
    set_user_trap_gate(INT_GATE_BP, exc_entries_start + INT_GATE_BP * 16);
    set_user_trap_gate(INT_GATE_DB, exc_entries_start + INT_GATE_DB * 16);
}
