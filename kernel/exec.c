// SPDX-License-Identifier: GPL-2.0-only
/**
 * kernel/exec.c
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#include <task.h>
#include <syscalls.h>
#include <signals.h>
#include <elf.h>
#include <fs.h>
#include <klib.h>
#include <print.h>
#include <serial.h>
#include <idt.h>
#include <delay.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <mm/pgtables.h>
#include <anon.h>
#include <pipe.h>
#include <socket.h>
#include <ptrace.h>

#define EXEC_STACK_PAGES  2048     //用户栈大小(8MB)
#define EXEC_STACK_PREFAULT_PAGES 8    //栈顶预映射页数,其余按需缺页
#define EXEC_MAX_ARGV     128      //最多参数个数
#define EXEC_MAX_ENVP     128      //最多环境变量个数
#define EXEC_ARG_MAX      65536    //单个参数/环境变量最大长度
#define EXEC_TMP_BLOCK_PAGES 16    //参数临时区每块页数(64KB)
#define EXEC_TMP_MAX_BLOCKS  16    //参数临时区最大块数(1MB)

#define IA32_FS_BASE 0xC0000100

static inline void exec_wrmsr(uint32_t msr, uint64_t val){
	uint32_t low = (uint32_t)val;
	uint32_t high = (uint32_t)(val >> 32);
	__asm__ volatile ("wrmsr" : : "a"(low), "d"(high), "c"(msr) : "memory");
}

//ELF加载结果
typedef struct elf_load_info {
    uint64_t entry;        //程序入口
    uint64_t phdr_addr;    //程序头表在内存中的地址(AT_PHDR)
    uint64_t phentsize;    //程序头表项大小(AT_PHENT)
    uint64_t phnum;        //程序头表项数(AT_PHNUM)
    uint64_t load_base;    //文件偏移0映射到的地址(AT_BASE)
    uint64_t dynamic_addr; //PT_DYNAMIC段地址
    uint64_t image_end;    //最高PT_LOAD段结束地址
    char     interp[256];  //PT_INTERP解释器路径
} elf_load_info_t;

#define INTERP_BASE 0x7f8000000000ULL //动态链接器(ld.so)加载基址
#define EXEC_PIE_BASE 0x400000ULL

//向新地址空间写数据
static int exec_fault_page(mm_struct *mm, uintptr_t vaddr){
    uintptr_t page = vaddr & PAGE_MASK;
    void *pa = Pmm_Malloc(1);
    if(!pa)return -1;
    memset((void*)PHYS_TO_VIRT((uintptr_t)pa), 0, PAGE_SIZE);
    uint64_t flags = PTE_PRESENT | PTE_USER | PTE_WRITABLE;
    if(cpu_nx_enabled)flags |= PTE_NO_EXECUTE;
    if(vmm_map_page((uintptr_t)mm->pgd, page, (uintptr_t)pa, flags) != 0){
        Pmm_Free(pa, 1);
        return -1;
    }
    mm->rss ++;
    return 0;
}

static int exec_write_mem(mm_struct *mm, uintptr_t vaddr, const void *src, uint64_t len){
    while(len){
        uintptr_t page = vaddr & PAGE_MASK;
        uintptr_t off  = vaddr & (PAGE_SIZE - 1);
        uint64_t chunk = len;
        if(chunk > PAGE_SIZE - off) chunk = PAGE_SIZE - off;
        uintptr_t *pte = (uintptr_t*)get_pte((uintptr_t)mm->pgd, page, 0, 0);
        if(!pte || !pte_is_present(*pte)){
            if(exec_fault_page(mm, page)) return -1;
            pte = (uintptr_t*)get_pte((uintptr_t)mm->pgd, page, 0, 0);
            if(!pte || !pte_is_present(*pte)) return -1;
        }
        memcpy((void*)PHYS_TO_VIRT(pte_get_paddr(*pte) + off), src, chunk);
        vaddr += chunk;
        src = (const uint8_t*)src + chunk;
        len -= chunk;
    }
    return 0;
}

//映射一页并填入文件数据(段首/段尾不对齐的页)
static int exec_map_partial(mm_struct *mm, fs_file_t *f, uintptr_t va, uint64_t prot,
                            uint64_t page_off, uint64_t foff, uint64_t flen){
    void *pa = Pmm_Malloc(1);
    if(!pa)return -1;
    char *k = (char*)PHYS_TO_VIRT((uintptr_t)pa);
    memset(k, 0, PAGE_SIZE);
    if(flen && FsReadAt(f, k + page_off, flen, foff) != flen){
        Pmm_Free(pa, 1);
        return -1;
    }
    uint64_t flags = PTE_PRESENT | PTE_USER;
    if(prot & VM_WRITE) flags |= PTE_WRITABLE;
    if(!(prot & VM_EXEC) && cpu_nx_enabled) flags |= PTE_NO_EXECUTE;
    if(vmm_map_page((uintptr_t)mm->pgd, va, (uintptr_t)pa, flags)){
        Pmm_Free(pa, 1);
        return -1;
    }
    mm->rss ++;
    return 0;
}

//建一个文件后端的 VMA
static int exec_map_file_vma(mm_struct *mm, uintptr_t start, uintptr_t end,uint64_t prot, vmm_file_t *vf, uint64_t pgoff){
    if(end <= start)return 0;
    if(vmm_mmap_vma(mm, start, end - start, prot))return -1;
    vm_area_t *v = find_vma(mm, start);
    if(!v || v->vm_start != start || v->vm_end != end)return -1;
    v->vm_file  = vmm_file_get(vf);
    v->vm_pgoff = pgoff;
    return 0;
}

//解析ELF文件并把PT_LOAD段映射进新地址空间,返回入口/程序头/解释器信息
static int elf_load(fs_file_t *f, mm_struct *mm, uint64_t preferred_base, elf_load_info_t *info){
    //读ELF头
    Elf64_Ehdr eh;
    if(FsSeek(f, 0, SEEK_SET) < 0)return -1;
    if(FsRead(f, &eh, sizeof(eh)) != sizeof(eh))return -1;
    //魔数与属性校验
    if(eh.e_ident[EI_MAG0] != ELFMAG0 || eh.e_ident[EI_MAG1] != ELFMAG1 || eh.e_ident[EI_MAG2] != ELFMAG2 || eh.e_ident[EI_MAG3] != ELFMAG3)return -1;
    if(eh.e_ident[EI_CLASS] != ELFCLASS64 || eh.e_ident[EI_DATA] != ELFDATA2LSB)return -1;
    if((eh.e_type != ET_EXEC && eh.e_type != ET_DYN) || eh.e_machine != EM_X86_64)return -1;
    if(eh.e_phentsize != sizeof(Elf64_Phdr))return -1;
    if(!eh.e_phnum || eh.e_phnum > 64)return -1;
    //读程序头表
    uint64_t ph_size = (uint64_t)eh.e_phnum * sizeof(Elf64_Phdr);
    void *ph_buf = Pmm_MallocVirt(1);
    if(!ph_buf) return -1;
    if((FsSeek(f, eh.e_phoff, SEEK_SET) < 0) || (FsRead(f, ph_buf, ph_size) != ph_size)){
        Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ph_buf), 1);
        return -1;
    }
    //提取PT_INTERP路径/PT_DYNAMIC地址
    uint64_t base_off = 0;//首个PT_LOAD
    uint64_t dyn_va = 0;
    int found_base = 0;
    //遍历程序头表
    for(uint64_t i = 0; i < eh.e_phnum; i++){
        Elf64_Phdr *ph = (Elf64_Phdr*)((uint8_t*)ph_buf + i * sizeof(Elf64_Phdr));
        if(ph->p_type == PT_INTERP){
            uint64_t ilen = ph->p_filesz;
            if(ilen > sizeof(info->interp) - 1) ilen = sizeof(info->interp) - 1;
            if(FsSeek(f, ph->p_offset, SEEK_SET) >= 0){
                memset(info->interp, 0, sizeof(info->interp));
                FsRead(f, info->interp, ilen);
            }
        }
        if(ph->p_type == PT_DYNAMIC) dyn_va = ph->p_vaddr;
        if(ph->p_type == PT_LOAD && !found_base){
            base_off = ph->p_vaddr - ph->p_offset;
            found_base = 1;
        }
    }
    if(!found_base){
        Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ph_buf), 1);
        return -1;
    }
    uint64_t load_base = (eh.e_type == ET_DYN) ? (preferred_base & PAGE_MASK) : base_off;
    uint64_t image_end = 0;//最高PT_LOAD段结束
    //文件映射共用一份打开描述,段页在缺页时才从文件读入
    vmm_file_t *vf = vmm_file_open(f);
    if(!vf){
        Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ph_buf), 1);
        return -1;
    }
    int ret = 0;
    for(uint64_t i = 0; i < eh.e_phnum && ret == 0; i++){
        Elf64_Phdr *ph = (Elf64_Phdr*)((uint8_t*)ph_buf + i * sizeof(Elf64_Phdr));
        if(ph->p_type != PT_LOAD) continue;
        //段运行时虚拟地址
        uint64_t seg_va = load_base + ph->p_vaddr - base_off;
        if(ph->p_memsz < ph->p_filesz || seg_va >= USER_VADDR_MAX || seg_va + ph->p_memsz > USER_VADDR_MAX){
            ret = -1; break;
        }
        if(((seg_va - ph->p_offset) & (PAGE_SIZE - 1)) != 0){
            ret = -1; break;
        }
        //权限转换
        uint64_t prot = 0;
        if(ph->p_flags & PF_R) prot |= VM_READ;
        if(ph->p_flags & PF_W) prot |= VM_WRITE;
        if(ph->p_flags & PF_X) prot |= VM_EXEC;
        uintptr_t map_start = seg_va & PAGE_MASK;
        uint64_t map_end = (seg_va + ph->p_memsz + PAGE_SIZE - 1) & PAGE_MASK;
        if(map_end > image_end)image_end = map_end;
        if(map_end > map_start && vmm_range_overlap(mm, map_start, map_end)){
            ret = -1;
            break;
        }
        uint64_t file_end = seg_va + ph->p_filesz;
        uintptr_t first_full = (uintptr_t)((seg_va + PAGE_SIZE - 1) & PAGE_MASK);
        uintptr_t after_head = map_start;
        //段起点不在页边界: 首段页先用匿名VMA占位
        if((uintptr_t)seg_va != map_start){
            uintptr_t hend = first_full < map_end ? first_full : map_end;
            if(vmm_mmap_vma(mm, map_start, hend - map_start, prot)){ ret = -1; break; }
            after_head = hend;
        }
        //文件覆盖的完整页建文件VMA, 其余尾部建匿名VMA(BSS按需给零页)
        if(after_head < map_end){
            uintptr_t tail_start = after_head;
            if(file_end > (uint64_t)after_head){
                uintptr_t fend = (uintptr_t)(file_end & PAGE_MASK);
                if(fend > after_head){
                    uint64_t pgoff = (ph->p_offset + (after_head - (uintptr_t)seg_va)) >> PAGE_SHIFT;
                    if(exec_map_file_vma(mm, after_head, fend, prot, vf, pgoff)){ ret = -1; break; }
                    tail_start = fend;
                }else if((file_end & (PAGE_SIZE - 1)) != 0){
                    tail_start = fend;
                }
            }
            if(tail_start < map_end){
                if(vmm_mmap_vma(mm, tail_start, map_end - tail_start, prot)){ ret = -1; break; }
            }
        }
        //段尾不对齐的页提前填好, 之后是零
        if((uintptr_t)seg_va != map_start){
            uintptr_t hend = first_full < map_end ? first_full : map_end;
            uint64_t flen = 0;
            if(file_end > seg_va){
                flen = (file_end < (uint64_t)hend ? file_end : (uint64_t)hend) - seg_va;
            }
            if(exec_map_partial(mm, f, map_start, prot, seg_va - map_start, ph->p_offset, flen)){
                ret = -1;
                break;
            }
        }
        if(after_head < map_end && file_end > (uint64_t)after_head && (file_end & (PAGE_SIZE - 1)) != 0){
            uintptr_t tp = (uintptr_t)(file_end & PAGE_MASK);
            if(tp >= after_head && tp < map_end){
                if(exec_map_partial(mm, f, tp, prot, 0, ph->p_offset + (tp - (uintptr_t)seg_va), file_end - tp)){
                    ret = -1;
                    break;
                }
            }
        }
    }
    vmm_file_put(vf);
    Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)ph_buf), 1);
    if(ret)return -1;
    //入口 = 加载基址 + (e_entry - base_off)
    info->entry = load_base + eh.e_entry - base_off;
    if(info->entry >= USER_VADDR_MAX)return -1;
    info->load_base = load_base;
    info->dynamic_addr = dyn_va ? (load_base + dyn_va - base_off) : 0;
    info->phentsize = eh.e_phentsize;
    info->phnum = eh.e_phnum;
    info->phdr_addr = load_base + eh.e_phoff;
    info->image_end = image_end;
    return 0;
}

//把argv拼成'\0'分隔的命令行存进任务
static void exec_set_cmdline(task_struct *t, char *const argv[], int argc){
    if(!t)return;
    int pos = 0;
    for(int i = 0;i < argc && pos < TASK_CMDLINE_MAX - 1;i ++){
        const char *a = argv ? argv[i] : NULL;
        if(!a)break;
        while(*a && pos < TASK_CMDLINE_MAX - 1)t->cmdline[pos ++] = *a ++;
        t->cmdline[pos ++] = 0;
    }
    t->cmdline_len = (uint32_t)pos;
    //进程名换成 rgv[0]去掉路径后的末段
    const char *p = (argv && argc > 0 && argv[0]) ? argv[0] : t->name;
    const char *base = p;
    for(const char *q = p;*q;q ++)if(*q == '/')base = q + 1;
    int n = 0;
    while(base[n] && n < (int)sizeof(t->name) - 1){
        t->name[n] = base[n];
        n ++;
    }
    t->name[n] = 0;
}

//用已打开的文件加载并执行新程序,接管f的关闭
static int do_execve_fs(const char *path, fs_file_t *f, char *const argv[], char *const envp[]){
    if(!current_task || !current_task->mm){
        FsClose(f);
        return -ENOENT;
    }
    if(FdTableUnshare()){
        FsClose(f);
        return -ENOMEM;//exec前分离共享的fd表
    }
    //记下可执行文件的属主与suid/sgid位
    uint16_t xmode = f->inode ? f->inode->i_mode : 0;
    uint32_t xuid  = f->inode ? f->inode->i_uid : 0;
    uint32_t xgid  = f->inode ? f->inode->i_gid : 0;
    _Bool nosuid   = (f->mnt && (f->mnt->mnt_flags & MS_NOSUID)) ? 1 : 0;
    _Bool set_euid = (!nosuid && (xmode & S_ISUID)) ? 1 : 0;
    _Bool set_egid = (!nosuid && (xmode & S_ISGID) && (xmode & S_IFMT) == S_IFREG) ? 1 : 0;
    //创建全新地址空间
    mm_struct *new_mm = vmm_create_address_space();
    if(!new_mm){
        FsClose(f);
        return -ENOMEM;
    }
    //加载程序段
    elf_load_info_t info;
    memset(&info, 0, sizeof(info));
    if(elf_load(f, new_mm, EXEC_PIE_BASE, &info)){
        FsClose(f);
        vmm_destroy_address_space(new_mm);
        return -ENOEXEC;//非合法ELF
    }
    FsClose(f);//关闭文件
    //堆起点紧跟程序映像末尾
    if(info.image_end){
        new_mm->start_brk = info.image_end;
        new_mm->brk       = info.image_end;
    }
    //若有PT_INTERP, 加载动态链接器到同一地址空间, 执行入口改为解释器入口
    uint64_t exec_entry = info.entry;
    uint64_t at_base = 0;
    if(info.interp[0]){
        fs_file_t lf;
        if(FsOpen(info.interp, O_RDONLY, &lf) != 0){
            vmm_destroy_address_space(new_mm);
            return -ENOENT;//动态链接器缺失
        }
        elf_load_info_t ldi;
        memset(&ldi, 0, sizeof(ldi));
        int lr = elf_load(&lf, new_mm, INTERP_BASE, &ldi);
        FsClose(&lf);
        if(lr){
            vmm_destroy_address_space(new_mm);
            return -ENOEXEC;
        }
        exec_entry = ldi.entry;
        at_base = ldi.load_base;
    }
    //映射用户栈
    uintptr_t stack_base = new_mm->start_stack;
    uint64_t stack_size = (uint64_t)EXEC_STACK_PAGES * PAGE_SIZE;
    uintptr_t stack_top = stack_base + PAGE_SIZE;
    uintptr_t stack_bottom = stack_top - stack_size;
    if(vmm_mmap_vma(new_mm, stack_bottom, stack_size, VM_READ | VM_WRITE)){
        vmm_destroy_address_space(new_mm);
        return -1;
    }
    for(uint64_t k = 0;k < EXEC_STACK_PREFAULT_PAGES;k ++){
        uintptr_t va = stack_top - (k + 1) * PAGE_SIZE;
        if(va < stack_bottom)break;
        if(exec_fault_page(new_mm, va)){
            vmm_destroy_address_space(new_mm);
            return -ENOMEM;
        }
    }
    //统计参数个数
    int argc = 0;
    while(argc < EXEC_MAX_ARGV && argv && argv[argc]) argc++;
    int envc = 0;
    while(envc < EXEC_MAX_ENVP && envp && envp[envc]) envc++;
    //构造新用户栈
    uintptr_t sp = stack_top;
    uintptr_t argv_va[EXEC_MAX_ARGV];
    uintptr_t envp_va[EXEC_MAX_ENVP];
    for(int i = envc - 1; i >= 0; i--){
        int len = strlen(envp[i]);
        if(len >= EXEC_ARG_MAX) goto fail;
        sp -= (uint64_t)len + 1;
        if(exec_write_mem(new_mm, sp, envp[i], (uint64_t)len + 1))goto fail;
        envp_va[i] = sp;
    }
    for(int i = argc - 1; i >= 0; i--){
        int len = strlen(argv[i]);
        if(len >= EXEC_ARG_MAX) goto fail;
        sp -= (uint64_t)len + 1;
        if(exec_write_mem(new_mm, sp, argv[i], (uint64_t)len + 1))goto fail;
        argv_va[i] = sp;
    }
    sp &= ~0xFULL;//16字节对齐
    //AT_EXECFN:被执行的路径字符串
    uintptr_t execfn_addr = 0;
    if(path){
        int plen = (int)strlen(path);
        if(plen < EXEC_ARG_MAX){
            sp -= (uint64_t)plen + 1;
            if(exec_write_mem(new_mm, sp, path, (uint64_t)plen + 1))goto fail;
            execfn_addr = sp;
        }
    }
    //AT_RANDOM:16字节随机数据(栈canary等)
    uint64_t rnd[2];
    rnd[0] = rdtsc();
    rnd[1] = 0x6c6f6379c0ffee00ULL;
    sp -= 16;
    if(exec_write_mem(new_mm, sp, rnd, 16)) goto fail;
    uintptr_t random_addr = sp;
    //AT_HWCAP
    uint32_t cpuid_edx;
    {
        uint32_t a, b, c, d;
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1));
        cpuid_edx = d;
    }
    //auxv辅助向量
    uint64_t auxv[][2] = {
        {AT_PHDR,   info.phdr_addr},
        {AT_PHENT,  info.phentsize},
        {AT_PHNUM,  info.phnum},
        {AT_BASE,   at_base},
        {AT_PAGESZ, PAGE_SIZE},
        {AT_HWCAP,  (uint64_t)cpuid_edx},
        {AT_ENTRY,  info.entry},
        {AT_SECURE, (set_euid || set_egid) ? 1U : 0U},
        {AT_RANDOM, random_addr},
        {AT_EXECFN, execfn_addr},
        {AT_NULL,   0},
    };
    int auxv_cnt = (int)(sizeof(auxv) / sizeof(auxv[0]));
    sp -= 8;                          //argc
    sp -= 8 * ((uint64_t)argc + 1);   //argv指针数组
    sp -= 8 * ((uint64_t)envc + 1);   //envp指针数组
    sp -= 8 * 2 * (uint64_t)auxv_cnt; //auxv数组
    sp -= 16;                         //对齐余量
    sp &= ~0xFULL;
    uintptr_t argc_addr = sp;
    uintptr_t argv_arr  = sp + 8;
    uintptr_t envp_arr  = sp + 8 * ((uint64_t)argc + 2);
    uintptr_t auxv_arr  = envp_arr + 8 * ((uint64_t)envc + 1);
    uint64_t argc_val = (uint64_t)argc;
    uint64_t null_ptr = 0;
    if(exec_write_mem(new_mm, argc_addr, &argc_val, 8))goto fail;
    for(int i = 0; i < argc; i++)if(exec_write_mem(new_mm, argv_arr + 8 * i, &argv_va[i], 8))goto fail;
    if(exec_write_mem(new_mm, argv_arr + 8 * argc, &null_ptr, 8))goto fail;
    for(int i = 0; i < envc; i++)if(exec_write_mem(new_mm, envp_arr + 8 * i, &envp_va[i], 8))goto fail;
    if(exec_write_mem(new_mm, envp_arr + 8 * envc, &null_ptr, 8))goto fail;
    for(int i = 0; i < auxv_cnt; i++){
        if(exec_write_mem(new_mm, auxv_arr + i * 16, auxv[i], 16)) goto fail;
    }
    sp = argc_addr;
    exec_set_cmdline(current_task, argv, argc);
    //替换当前任务地址空间
    task_struct *t = current_task;
    mm_struct *old_mm = t->mm;
    t->mm = new_mm;
    set_cr3((uintptr_t)new_mm->pgd);
    mmput(old_mm);
    if(set_euid)t->cred.euid = t->cred.suid = t->cred.fsuid = xuid;
    if(set_egid)t->cred.egid = t->cred.sgid = t->cred.fsgid = xgid;
    //清除FS基址(竞态修复: 字段与MSR必须原子更新)
    cli();
    t->fs_base = 0;
    exec_wrmsr(IA32_FS_BASE, 0);
    sti();
    //清除调试寄存器
    __asm__ volatile("mov %0, %%dr6" : : "r"(0ULL));
    __asm__ volatile("mov %0, %%dr7" : : "r"(0ULL));
    SignalExecReset(t);
    //修改syscall帧
    uint64_t *p = (uint64_t*)(user_kernel_stack_top - 128);
    for(int i = 0; i < 16; i++) p[i] = 0;
    p[4]  = 0x202;//用户RFLAGS(IF)
    p[9]  = argc_val;//rdi=argc
    p[10] = argv_arr;//rsi=argv
    p[12] = exec_entry;//用户程序入口(有解释器时为ld.so入口)
    p[14] = 0;//rax=0
    p[15] = sp;//用户RSP=新栈顶
    if(t->vfork_parent > 0){
        task_struct *vp = TaskFind(t->vfork_parent);
        if(vp){ vp->vfork_waiting = 0; TaskWake(vp); }
        t->vfork_parent = 0;
    }
    return 0;
fail:
    vmm_destroy_address_space(new_mm);
    return -ENOEXEC;//栈/参数构建失败
}

//打开文件并加载执行新程序
int do_execve(const char *path, char *const argv[], char *const envp[]){
    if(!current_task || !current_task->mm) return -1;
    fs_file_t f;
    if(FsOpen(path, O_RDONLY, &f) != 0) return -ENOENT;
    return do_execve_fs(path, &f, argv, envp);
}

//解析文件头部的#!行
static int parse_shebang(const char *buf, int n, char *interp, int ilen, char *arg, int alen){
    if(n < 3 || buf[0] != '#' || buf[1] != '!')return -1;
    int i = 2;
    while(i < n && (buf[i] == ' ' || buf[i] == '\t'))i ++;
    int s = i;
    while(i < n && buf[i] != ' ' && buf[i] != '\t' && buf[i] != '\n' && buf[i] != '\r')i ++;
    int len = i - s;
    if(len <= 0 || len >= ilen)return -1;
    memcpy(interp, buf + s, (size_t)len);
    interp[len] = 0;
    arg[0] = 0;
    while(i < n && (buf[i] == ' ' || buf[i] == '\t'))i ++;
    int as = i;
    while(i < n && buf[i] != ' ' && buf[i] != '\t' && buf[i] != '\n' && buf[i] != '\r')i ++;
    len = i - as;
    if(len > 0 && len < alen){
        memcpy(arg, buf + as, (size_t)len);
        arg[len] = 0;
    }
    return 0;
}

//从dentry向上拼出绝对路径
static int dentry_path(struct dentry *d, char *buf, int len){
    char tmp[512];
    int pos = (int)sizeof(tmp);
    while(d && d->d_parent && d->d_parent != d){
        int nl = (int)d->d_name_len;
        if(nl <= 0 || pos - nl - 1 < 0)break;
        pos -= nl;
        memcpy(tmp + pos, d->d_name, (size_t)nl);
        pos --;
        tmp[pos] = '/';
        d = d->d_parent;
    }
    int n = (int)sizeof(tmp) - pos;
    if(n <= 0){
        if(len > 1){ buf[0] = '/'; buf[1] = 0; return 1; }
        return -1;
    }
    if(n >= len)n = len - 1;
    memcpy(buf, tmp + pos, (size_t)n);
    buf[n] = 0;
    return n;
}

//参数临时区的分块分配状态
typedef struct exec_argbuf {
    void *blocks[EXEC_TMP_MAX_BLOCKS];//已分配块
    int   nblocks;                    //已分配块数
    char *cur;                        //当前块写指针
    uint64_t left;                    //当前块剩余字节
} exec_argbuf_t;

//分配一个参数临时块
static int exec_argbuf_new(exec_argbuf_t *b){
    if(b->nblocks >= EXEC_TMP_MAX_BLOCKS)return -1;
    void *p = Pmm_MallocVirt(EXEC_TMP_BLOCK_PAGES);
    if(!p)return -1;
    b->blocks[b->nblocks ++] = p;
    b->cur = (char*)p;
    b->left = (uint64_t)EXEC_TMP_BLOCK_PAGES * PAGE_SIZE;
    return 0;
}

//把用户字符串拷进参数临时区, 返回内核地址
static char *exec_argbuf_put(exec_argbuf_t *b, const char *usrc){
    if(!b->cur && exec_argbuf_new(b))return NULL;
    if(b->left < 2 && exec_argbuf_new(b))return NULL;
    char *r = b->cur;
    long max = (long)(b->left < EXEC_ARG_MAX ? b->left : EXEC_ARG_MAX);
    long n = strncpy_from_user(r, usrc, max);
    if(n < 0)return NULL;
    //块尾可能截断长参数, 换新块重拷
    if(n == max - 1 && max < EXEC_ARG_MAX){
        if(exec_argbuf_new(b))return NULL;
        r = b->cur;
        n = strncpy_from_user(r, usrc, EXEC_ARG_MAX);
        if(n < 0)return NULL;
    }
    b->cur += n + 1;
    b->left -= (uint64_t)(n + 1);
    return r;
}

//释放参数临时区全部块
static void exec_argbuf_free(exec_argbuf_t *b){
    for(int i = 0;i < b->nblocks;i ++)
        Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)b->blocks[i]), EXEC_TMP_BLOCK_PAGES);
    b->nblocks = 0;
    b->cur = NULL;
    b->left = 0;
}

static long exec_common(const char *path_in, long argv, long envp){
    char kpath[512];
    int pi = 0;
    for(; path_in[pi] && pi < (int)sizeof(kpath) - 1;pi ++)kpath[pi] = path_in[pi];
    kpath[pi] = 0;
    //解析argv/envp到分块临时区
    exec_argbuf_t ab;
    memset(&ab, 0, sizeof(ab));
    char *kargv[EXEC_MAX_ARGV + 1];
    char *kenvp[EXEC_MAX_ENVP + 1];
    int argc = 0;
    if(argv){
        for(; argc < EXEC_MAX_ARGV; argc++){
            uintptr_t up;
            if(copy_from_user(&up, (void*)((char**)argv + argc), sizeof(up)))goto err;
            if(!up) break;
            char *s = exec_argbuf_put(&ab, (const char*)up);
            if(!s) goto err;
            kargv[argc] = s;
        }
    }
    kargv[argc] = NULL;
    int envc = 0;
    if(envp){
        for(; envc < EXEC_MAX_ENVP; envc++){
            uintptr_t up;
            if(copy_from_user(&up, (void*)((char**)envp + envc), sizeof(up))) goto err;
            if(!up) break;
            char *s = exec_argbuf_put(&ab, (const char*)up);
            if(!s) goto err;
            kenvp[envc] = s;
        }
    }
    kenvp[envc] = NULL;
    //打开目标文件并读头部判断脚本
    fs_file_t tf;
    if(FsOpen(kpath, O_RDONLY, &tf) != 0){
        exec_argbuf_free(&ab);
        return -ENOENT;
    }
    char hdr[128];
    int64_t hn = FsRead(&tf, hdr, (uint64_t)sizeof(hdr));
    char interp[256], iarg[256];
    long r;
    if(hn >= 3 && parse_shebang(hdr, (int)hn, interp, (int)sizeof(interp), iarg, (int)sizeof(iarg)) == 0){
        FsClose(&tf);
        char *nargv[EXEC_MAX_ARGV + 1];
        int k = 0;
        nargv[k ++] = interp;
        if(iarg[0])nargv[k ++] = iarg;
        nargv[k ++] = kpath;
        for(int i = 1;i < argc && k < EXEC_MAX_ARGV;i ++)nargv[k ++] = kargv[i];
        nargv[k] = NULL;
        r = do_execve(interp, nargv, envc ? kenvp : NULL);
    }else{
        r = do_execve_fs(kpath, &tf, argc ? kargv : NULL, envc ? kenvp : NULL);
    }
    exec_argbuf_free(&ab);
    if(r == 0){
        {
            int n = 0;
            while(kpath[n])n ++;
            if(n >= 6){
                const char *q = kpath + n - 6;
                if(q[0]=='a'&&q[1]=='g'&&q[2]=='e'&&q[3]=='t'&&q[4]=='t'&&q[5]=='y'){
                    k_sigaction_t *tbl = (k_sigaction_t*)current_task->sigacts;
                    if(tbl){
                        tbl[SIGHUP].handler = SIG_IGN;
                        tbl[SIGHUP].flags = 0;
                        tbl[SIGHUP].mask = 0;
                    }
                }
            }
        }
        for(int i = 3;i < MAX_FD;i ++){
            fs_file_t *f = &current_task->files[i];
            if(!f->used || !(f->flags & O_CLOEXEC))continue;
            if(f->anon)AnonPut(f->anon);
            else if(f->pipe)pipeCloseEnd((struct pipe*)f->pipe, (f->flags & O_ACCMODE) == O_WRONLY);
            else FsClose(f);
            f->anon    = NULL;
            f->pipe    = NULL;
            f->inode   = NULL;
            f->dentry  = NULL;
            f->mnt     = NULL;
            f->f       = NULL;
            f->tty_mark = false;
            f->flags   = 0;
            f->used    = false;
        }
    }
    if(r == 0)PtraceExecStop();//被跟踪时在exec成功后停下
    return r;
err:
    exec_argbuf_free(&ab);
    return -EFAULT;
}

//系统调用入口
long sys_execve(long path, long argv, long envp, long a4, long a5, long a6){
    (void)a4; (void)a5; (void)a6;
    if(!current_task || !current_task->mm)return -ENOSYS;
    char kpath[512];
    if(strncpy_from_user(kpath, (void*)path, (long)sizeof(kpath)) < 0)return -EFAULT;
    {
        const char *p = NULL;
        if(strncmp(kpath, "/proc/self/fd/", 14) == 0)p = kpath + 14;
        else if(strncmp(kpath, "/proc/thread-self/fd/", 21) == 0)p = kpath + 21;
        else if(strncmp(kpath, "/dev/fd/", 8) == 0)p = kpath + 8;
        else if(strncmp(kpath, "/proc/", 6) == 0){
            const char *q = kpath + 6, *r = q;
            while(*r >= '0' && *r <= '9')r ++;
            if(r != q && strncmp(r, "/fd/", 4) == 0)p = r + 4;
        }
        if(p && *p){
            int fd = 0;
            const char *s = p;
            for(; *s; s ++){
                if(*s < '0' || *s > '9'){ fd = -1; break; }
                fd = fd * 10 + (*s - '0');
                if(fd >= MAX_FD){ fd = -1; break; }
            }
            if(fd >= 0 && current_task->files[fd].used && current_task->files[fd].dentry){
                char rp[512];
                if(dentry_path(current_task->files[fd].dentry, rp, (int)sizeof(rp)) > 0){
                    int i = 0;
                    for(; rp[i] && i < (int)sizeof(kpath) - 1; i ++)kpath[i] = rp[i];
                    kpath[i] = 0;
                }
            }
        }
    }
    long er = exec_common(kpath, argv, envp);
    return er;
}

/*
 * int execveat(int dirfd, const char *pathname, char *const argv[],
 *              char *const envp[], int flags)
 * systemd 的 executor 用 execveat(fd, "", ..., AT_EMPTY_PATH) 来执行已经打开的可执行文件
 */
long sys_execveat(long dirfd, long path, long argv, long envp, long flags, long a6){
    (void)a6;
    if(!current_task || !current_task->mm)return -ENOSYS;
    if(!path)return -EFAULT;
    char kpath[512];
    if(strncpy_from_user(kpath, (void*)path, (long)sizeof(kpath)) < 0)return -EFAULT;
    if(kpath[0] == 0){
        //AT_EMPTY_PATH: 执行 dirfd 指向的文件
        if(!(flags & AT_EMPTY_PATH))return -ENOENT;
        if(dirfd < 0 || dirfd >= MAX_FD || !current_task->files[dirfd].used)return -EBADF;
        struct dentry *d = current_task->files[dirfd].dentry;
        if(!d || !d->d_inode)return -EBADF;
        if(dentry_path(d, kpath, (int)sizeof(kpath)) <= 0)return -ENOENT;
    }else if(kpath[0] != '/' && dirfd != AT_FDCWD){
        //相对 dirfd 的路径: 拼成绝对路径
        if(dirfd < 0 || dirfd >= MAX_FD || !current_task->files[dirfd].used)return -EBADF;
        char base[512], full[1024];
        int bl = dentry_path(current_task->files[dirfd].dentry, base, (int)sizeof(base));
        if(bl <= 0)return -ENOENT;
        int k = 0;
        for(int i = 0;i < bl && k < (int)sizeof(full) - 1;i ++)full[k ++] = base[i];
        if(k == 0 || full[k - 1] != '/')full[k ++] = '/';
        for(int i = 0;kpath[i] && k < (int)sizeof(full) - 1;i ++)full[k ++] = kpath[i];
        full[k] = 0;
        if(k >= (int)sizeof(kpath))return -ENAMETOOLONG;
        for(int i = 0;i <= k;i ++)kpath[i] = full[i];
    }
    long ea = exec_common(kpath, argv, envp);
    return ea;
}
