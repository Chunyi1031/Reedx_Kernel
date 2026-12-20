// SPDX-License-Identifier: GPL-2.0-only
/**
 * mm/vmm.c
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#include <mm/vmm.h>
#include <mm/pgtables.h>
#include <mm/pmm.h>
#include <boot.h>
#include <print.h>
#include <task.h>
#include <fs.h>
#include <vfs.h>
#include <anon.h>

void InitKernelMapping() {
    //遍历所有物理内存描述符，逐页映射
    BootParam *bp = SYSTEM_BootParam;
    int desc_count = bp->MemoryInfo.MapSize / bp->MemoryInfo.DescriptorSize;
    for(int i = 0;i < desc_count;i ++){
        UEFI_MEMORY_DESCRIPTOR* desc =(UEFI_MEMORY_DESCRIPTOR*)(bp->MemoryInfo.Buffer + i * bp->MemoryInfo.DescriptorSize);
        if((!desc) || (!desc->PhysicalStart))continue;
        uint32_t type = desc->Type;
        if((type != CONVENTIONAL_MEMORY) && (type != BOOT_SERVICES_CODE) && (type != BOOT_SERVICES_DATA) && (type != RUNTIME_SERVICES_CODE) && (type != RUNTIME_SERVICES_DATA)\
        && (type != LOADER_CODE) && (type != LOADER_DATA) && (type != ACPI_RECLAIM_MEMORY))continue;
        uintptr_t paddr = desc->PhysicalStart;
        uintptr_t vaddr = PHYS_TO_VIRT(paddr);
        uint64_t pages = desc->NumberOfPages;
        for(uint64_t j = 0;j < pages;j ++){
            uintptr_t pa = paddr + j * PAGE_SIZE;
            uintptr_t va = vaddr + j * PAGE_SIZE;
            vmm_map_page(KERNEL_PML4, va, pa, PTE_PRESENT | PTE_WRITABLE | PTE_CAN_COVERED);
        }
    }
    //再次逐页映射可用物理内存
    for (int i = 0; i < MemDescNum; i++) {
        uintptr_t paddr = MemDescAddr[i].Address;//获取地址
        uint64_t pages = MemDescAddr[i].PageSize;//获取页数量
        //逐页映射
        for(uint64_t j = 0; j < pages; j++) {
            uintptr_t pa = paddr + j * PAGE_SIZE;
            vmm_map_page(KERNEL_PML4, PHYS_TO_VIRT(pa), pa, PTE_PRESENT | PTE_WRITABLE | PTE_CAN_COVERED);
        }
    }
    //映射内核
    if (bp && bp->KernelAddress && bp->KernelSize) {
        uint64_t k_pages = (bp->KernelSize + PAGE_SIZE - 1) / PAGE_SIZE;
        for (uint64_t j = 0; j < k_pages; j++) {
            uintptr_t pa = bp->KernelAddress + j * PAGE_SIZE;
            vmm_map_page(KERNEL_PML4, PHYS_TO_VIRT(pa), pa, PTE_PRESENT | PTE_WRITABLE | PTE_CAN_COVERED);
        }
    }
    //映射内核栈
    if (bp && bp->KernelStackAddress && bp->KernelStackSize) {
        uint64_t s_pages = (bp->KernelStackSize + PAGE_SIZE - 1) / PAGE_SIZE;
        for (uint64_t j = 0; j < s_pages; j++) {
            uintptr_t pa = bp->KernelStackAddress + j * PAGE_SIZE;
            vmm_map_page(KERNEL_PML4, PHYS_TO_VIRT(pa), pa, PTE_PRESENT | PTE_WRITABLE | PTE_CAN_COVERED);
        }
    }
    //映射帧缓冲
    if (bp && bp->ScreenInfo.FrameBuffer && bp->ScreenInfo.FrameBuffer_Size) {
        uintptr_t fb_phys = (uintptr_t)bp->ScreenInfo.FrameBuffer & PAGE_MASK;
        uint64_t fb_pages = (bp->ScreenInfo.FrameBuffer_Size + PAGE_SIZE - 1) / PAGE_SIZE;
        for (uint64_t j = 0; j < fb_pages; j++) {
            uintptr_t pa = fb_phys + j * PAGE_SIZE;
            vmm_map_page(KERNEL_PML4, PHYS_TO_VIRT(pa), pa, PTE_PRESENT | PTE_WRITABLE | PTE_CAN_COVERED);
        }
        SYSTEM_FrameBuffer = (uint32_t*)PHYS_TO_VIRT((uintptr_t)bp->ScreenInfo.FrameBuffer);//更新帧缓冲区地址
    }
    //映射LAPIC/IOAPIC MMIO到高半
    vmm_map_page(KERNEL_PML4, PHYS_TO_VIRT(0xFEE00000), 0xFEE00000, PTE_PRESENT | PTE_WRITABLE);
    vmm_map_page(KERNEL_PML4, PHYS_TO_VIRT(0xFEC00000), 0xFEC00000, PTE_PRESENT | PTE_WRITABLE);
    PmmSwitchToHigh();//设置PMM到高半区
    kernel_high_ready = 1;//高半区映射建立完成
}

__attribute__((noinline, naked))
void switch_kernel_stack_to_high(void) {
    __asm__ volatile(
        "mov %%rsp, %%rax\n\t"
        "mov $0xFFFF800000000000, %%rbx\n\t"
        "add %%rbx, %%rax\n\t"
        "mov (%%rsp), %%rcx\n\t"
        "sub $8, %%rax\n\t"
        "mov %%rcx, (%%rax)\n\t"
        "mov %%rax, %%rsp\n\t"
        "and $0xFFFFFFFFFFFFFFF0, %%rsp\n\t"
        "ret\n\t"
        :
        :
        : "rax", "rbx", "rcx", "memory"
    );
}

void switch_kernel_info_to_high(void) {
    uintptr_t old_rsp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(old_rsp));//获取栈
    uintptr_t new_rsp = PHYS_TO_VIRT(old_rsp);
    //确保当前 RSP 所在页及前一页在高地址已映射（栈向下增长）
    uintptr_t cur_page = old_rsp & PAGE_MASK;
    for (int i = 0; i < 2; i++) {
        uintptr_t pa = cur_page - i * PAGE_SIZE;
        uintptr_t *pte = (uintptr_t*)get_pte(KERNEL_PML4, PHYS_TO_VIRT(pa), 0, 0);
        if (!pte || !pte_is_present(*pte)) {
            vmm_map_page(KERNEL_PML4, PHYS_TO_VIRT(pa), pa, PTE_PRESENT | PTE_WRITABLE | PTE_CAN_COVERED);
        }
    }
    current_task->context.rsp = new_rsp;
}

//在head后面插入节点（头插法）
static inline void list_add(struct list_node *node, struct list_node *head) {
    node->next = head->next;
    node->prev = head;
    head->next->prev = node;
    head->next = node;
}
//在head前面插入节点（尾插法）
static inline void list_add_tail(struct list_node *node, struct list_node *head) {
    node->prev = head->prev;
    node->next = head;
    head->prev->next = node;
    head->prev = node;
}
//删除节点
static inline void list_del(struct list_node *node) {
    node->prev->next = node->next;
    node->next->prev = node->prev;
    node->prev = NULL;
    node->next = NULL;
}
//判断链表是否为空
static inline _Bool list_empty(struct list_node *head) {
    return head->next == head;
}
//判断节点是否在链表中（是否被删除）
static inline _Bool list_has_node(struct list_node *node) {
    return node->prev != NULL && node->next != NULL;
}
#define offsetof(type, member) ((size_t)&(((type*)0)->member))
#define container_of(ptr, type, member) ((type*)((char*)(ptr) - offsetof(type, member)))
#define list_for_each(pos, head) for(pos = (head)->next; pos != (head); pos = pos->next) //正向遍历（不安全删除）
#define list_for_each_safe(pos, tmp, head) for(pos = (head)->next, tmp = pos->next;pos != (head);pos = tmp, tmp = pos->next) //正向遍历（安全删除）
#define list_for_each_prev(pos, head) for(pos = (head)->prev; pos != (head); pos = pos->prev) //反向遍历（不安全删除）
#define list_for_each_entry(pos, head, member) \
    for(pos = container_of((head)->next, typeof(*pos), member); &pos->member != (head); pos = container_of(pos->member.next, typeof(*pos), member))
#define list_for_each_entry_safe(pos, tmp, head, member) \
    for(pos = container_of((head)->next, typeof(*pos), member), tmp = container_of(pos->member.next, typeof(*tmp), member); &pos->member != (head); pos = tmp, tmp = container_of(tmp->member.next, typeof(*tmp), member))


//按已有打开描述再开一份
vmm_file_t *vmm_file_open(struct fs_file *src){
    if(!src || !src->dentry || !src->dentry->d_inode)return NULL;
    vmm_file_t *vf = (vmm_file_t*)Pmm_MallocVirt(1);
    if(!vf)return NULL;
    memset(vf, 0, PAGE_SIZE);
    struct fs_file *ff = (struct fs_file*)((char*)vf + 64);
    int oflags = O_RDONLY;
    if((src->flags & O_ACCMODE) != O_RDONLY)oflags = O_RDWR;
    if(FsOpenDentry(src->dentry, src->mnt, oflags, ff)){
        Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)vf), 1);
        return NULL;
    }
    vf->refs = 1;
    vf->ff = ff;
    return vf;
}

vmm_file_t *vmm_file_get(vmm_file_t *vf){
    if(vf)__sync_fetch_and_add(&vf->refs,1);
    return vf;
}

void vmm_file_put(vmm_file_t *vf){
    if(!vf)return;
    int left = __sync_fetch_and_sub(&vf->refs,1);
    if(left <= 0)return;
    if(left > 1)return;
    //释放文件映射的打开描述
    if(vf->ff && vf->ff->f){
        FilePut(vf->ff->f);
        vf->ff->f = NULL;
        vf->ff->used = false;
    }
    Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)vf), 1);
}

//把文件里对应的那一页读进物理页
int vmm_file_fill_page(vm_area_t *vma, uintptr_t page_va, uintptr_t kpage){
    if(!vma || !vma->vm_file || !vma->vm_file->ff || !kpage)return -1;
    struct fs_file *ff = vma->vm_file->ff;
    //计算偏移
    uint64_t fsz = (ff->inode ? ff->inode->i_size : 0);
    uint64_t off = (vma->vm_pgoff + (page_va - vma->vm_start) / PAGE_SIZE) * PAGE_SIZE;
    //私有映射超出文件末尾的部分读为零页,共享映射才按SIGBU处理
    if(off >= fsz){
        if(vma->vm_flags & VM_SHARED)return -1;
        return 0;
    }
    //计算要读的字节数，最多读一页
    uint64_t want = fsz - off;
    if(want > PAGE_SIZE)want = PAGE_SIZE;
    char *dst = (char*)PHYS_TO_VIRT(kpage);
    //读取
    uint64_t got = 0;
    while(got < want){
        uint64_t n = FsReadAt(ff, dst + got, want - got, off + got);
        if(!n)break;
        got += n;
    }
    if(got != want)return -1;//短读
    return 0;
}

//同一(inode, 页号)在所有进程的共享映射里共用一张物理页
#define FP_MAX_ENTRIES  8192
#define FP_HASH_BITS    10
#define FP_HASH_SIZE    (1u << FP_HASH_BITS)
#define FP_NIL          0xFFFFFFFFu

typedef struct fpage_ent {
    struct inode *fp_inode;   //文件inode
    uint64_t      fp_pgoff;   //文件内页号
    uintptr_t     fp_page;    //物理页
    uint32_t      fp_refs;    //被映射次数
    uint32_t      fp_next;    //哈希链/空闲链
    uint32_t      fp_phnext;  //按物理页地址哈希的链
} fpage_ent_t;

static fpage_ent_t g_fp_ent[FP_MAX_ENTRIES];
static uint32_t    g_fp_hash[FP_HASH_SIZE];
static uint32_t    g_fp_phash[FP_HASH_SIZE];
static uint32_t    g_fp_free;
static _Bool       g_fp_inited;
static spinlock_t  g_fp_lock = {0};

//初始化哈希表
static uint32_t fp_hash(struct inode *ino, uint64_t pgoff){
    uint64_t h = (uint64_t)(uintptr_t)ino * 0x9E3779B97F4A7C15ULL;
    h ^= pgoff * 0xC2B2AE3D27D4EB4FULL;
    h ^= h >> 29;
    return (uint32_t)(h & (FP_HASH_SIZE - 1));
}

//按物理页地址取哈希桶
static uint32_t fp_phash(uintptr_t page){
    uint64_t h = (uint64_t)page * 0x9E3779B97F4A7C15ULL;
    h ^= h >> 29;
    return (uint32_t)(h & (FP_HASH_SIZE - 1));
}

//初始化文件页缓存
static void fp_init(void){
    if(g_fp_inited)return;
    for(uint32_t i = 0; i < FP_HASH_SIZE; i ++){
        g_fp_hash[i] = FP_NIL;
        g_fp_phash[i] = FP_NIL;
    }
    for(uint32_t i = 0; i < FP_MAX_ENTRIES; i ++){
        g_fp_ent[i].fp_next = (i + 1 < FP_MAX_ENTRIES) ? (i + 1) : FP_NIL;
        g_fp_ent[i].fp_phnext = FP_NIL;
    }
    g_fp_free = 0;
    g_fp_inited = true;
}

//查找条目
static uint32_t fp_find(struct inode *ino, uint64_t pgoff){
    uint32_t i = g_fp_hash[fp_hash(ino, pgoff)];
    while(i != FP_NIL){
        if(g_fp_ent[i].fp_inode == ino && g_fp_ent[i].fp_pgoff == pgoff)return i;
        i = g_fp_ent[i].fp_next;
    }
    return FP_NIL;
}

//摘掉一个条目并归还物理页
static void fp_remove(uint32_t i){
    uint32_t *pp = &g_fp_hash[fp_hash(g_fp_ent[i].fp_inode, g_fp_ent[i].fp_pgoff)];
    while(*pp != FP_NIL){
        if(*pp == i){ *pp = g_fp_ent[i].fp_next; break; }
        pp = &g_fp_ent[*pp].fp_next;
    }
    uint32_t *qp = &g_fp_phash[fp_phash(g_fp_ent[i].fp_page)];
    while(*qp != FP_NIL){
        if(*qp == i){ *qp = g_fp_ent[i].fp_phnext; break; }
        qp = &g_fp_ent[*qp].fp_phnext;
    }
    Pmm_Free((void*)g_fp_ent[i].fp_page, 1);
    g_fp_ent[i].fp_inode = NULL;
    g_fp_ent[i].fp_page  = 0;
    g_fp_ent[i].fp_refs  = 0;
    g_fp_ent[i].fp_phnext = FP_NIL;
    g_fp_ent[i].fp_next  = g_fp_free;
    g_fp_free = i;
}

//按(inode,页号)释放一次引用
static void fp_unref(struct inode *ino, uint64_t pgoff){
    uint64_t lk;
    spin_lock_irqsave(&g_fp_lock, lk);
    uint32_t i = fp_find(ino, pgoff);
    if(i != FP_NIL && g_fp_ent[i].fp_refs){
        g_fp_ent[i].fp_refs --;
        if(!g_fp_ent[i].fp_refs)fp_remove(i);
    }
    spin_unlock_irqrestore(&g_fp_lock, lk);
}

//引用加一
static void fp_ref_page(uintptr_t page){
    uint64_t lk;
    spin_lock_irqsave(&g_fp_lock, lk);
    uint32_t i = g_fp_phash[fp_phash(page)];
    while(i != FP_NIL){
        if(g_fp_ent[i].fp_page == page && g_fp_ent[i].fp_refs){
            g_fp_ent[i].fp_refs ++;
            break;
        }
        i = g_fp_ent[i].fp_phnext;
    }
    spin_unlock_irqrestore(&g_fp_lock, lk);
}

//取一页共享文件页(引用加一)
uintptr_t vmm_file_shared_page(vm_area_t *vma, uintptr_t page_va){
    if(!vma || !vma->vm_file || !vma->vm_file->ff || !vma->vm_file->ff->inode)return 0;
    struct inode *ino = vma->vm_file->ff->inode;
    uint64_t pgoff = vma->vm_pgoff + (page_va - vma->vm_start) / PAGE_SIZE;
    uint64_t lk;
    spin_lock_irqsave(&g_fp_lock, lk);
    fp_init();
    uint32_t i = fp_find(ino, pgoff);
    if(i != FP_NIL){
        g_fp_ent[i].fp_refs ++;
        uintptr_t page = g_fp_ent[i].fp_page;
        spin_unlock_irqrestore(&g_fp_lock, lk);
        return page;
    }
    if(g_fp_free == FP_NIL){
        spin_unlock_irqrestore(&g_fp_lock, lk);
        return 0;
    }
    spin_unlock_irqrestore(&g_fp_lock, lk);
    void *pg = Pmm_Malloc(1);
    if(!pg)return 0;
    memset((void*)PHYS_TO_VIRT((uintptr_t)pg), 0, PAGE_SIZE);
    if(vmm_file_fill_page(vma, page_va, (uintptr_t)pg) != 0){
        Pmm_Free(pg, 1);
        return 0;
    }
    spin_lock_irqsave(&g_fp_lock, lk);
    i = fp_find(ino, pgoff);
    if(i != FP_NIL){
        g_fp_ent[i].fp_refs ++;
        uintptr_t page = g_fp_ent[i].fp_page;
        spin_unlock_irqrestore(&g_fp_lock, lk);
        Pmm_Free(pg, 1);
        return page;
    }
    i = g_fp_free;
    g_fp_free = g_fp_ent[i].fp_next;
    g_fp_ent[i].fp_inode = ino;
    g_fp_ent[i].fp_pgoff = pgoff;
    g_fp_ent[i].fp_page  = (uintptr_t)pg;
    g_fp_ent[i].fp_refs  = 1;
    uint32_t b = fp_hash(ino, pgoff);
    g_fp_ent[i].fp_next = g_fp_hash[b];
    g_fp_hash[b] = i;
    uint32_t ph = fp_phash((uintptr_t)pg);
    g_fp_ent[i].fp_phnext = g_fp_phash[ph];
    g_fp_phash[ph] = i;
    spin_unlock_irqrestore(&g_fp_lock, lk);
    return (uintptr_t)pg;
}

void vmm_file_shared_unref(vm_area_t *vma, uintptr_t page_va){
    if(!vma || !vma->vm_file || !vma->vm_file->ff || !vma->vm_file->ff->inode)return;
    struct inode *ino = vma->vm_file->ff->inode;
    uint64_t pgoff = vma->vm_pgoff + (page_va - vma->vm_start) / PAGE_SIZE;
    fp_unref(ino, pgoff);
}

void vmm_file_shared_unref_vma(vm_area_t *vma, uintptr_t from, uintptr_t to){
    if(!vma || !vma->vm_mm || !vma->vm_mm->pgd || !vma->vm_file)return;
    if(from < vma->vm_start)from = vma->vm_start;
    if(to > vma->vm_end)to = vma->vm_end;
    for(uintptr_t va = from & PAGE_MASK; va < to; va += PAGE_SIZE){
        uint64_t *pte = (uint64_t*)get_pte((uintptr_t)vma->vm_mm->pgd, va, 0, 0);
        if(!pte || !pte_is_present(*pte) || !(*pte & PTE_SHARED_FILE))continue;
        vmm_file_shared_unref(vma, va);
    }
}

void vmm_file_writeback(mm_struct *mm, vm_area_t *vma, uintptr_t from, uintptr_t to){
    if(!mm || !mm->pgd || !vma || !vma->vm_file)return;
    if((vma->vm_flags & (VM_SHARED | VM_WRITE)) != (VM_SHARED | VM_WRITE))return;
    struct fs_file *ff = vma->vm_file->ff;
    if(!ff)return;
    if(from < vma->vm_start)from = vma->vm_start;
    if(to > vma->vm_end)to = vma->vm_end;
    if(from >= to)return;
    uint64_t fsz = (ff->inode ? ff->inode->i_size : 0);
    for(uintptr_t va = from & PAGE_MASK; va < to; va += PAGE_SIZE){
        uint64_t *pte = (uint64_t*)get_pte((uintptr_t)mm->pgd, va, 0, 0);
        if(!pte || !pte_is_present(*pte))continue;
        uintptr_t pa = pte_get_paddr(*pte);
        if(!pa)continue;
        uint64_t off = (vma->vm_pgoff + (va - vma->vm_start) / PAGE_SIZE) * PAGE_SIZE;
        uint64_t want;
        if(off < fsz){
            want = fsz - off;
            if(want > PAGE_SIZE)want = PAGE_SIZE;
        }else{
            want = PAGE_SIZE;
        }
        FsSeek(ff, (int64_t)off, SEEK_SET);
        FsWrite(ff, (void*)PHYS_TO_VIRT(pa), want);
    }
}

//把共享匿名映射的脏页写回对象
void vmm_anon_writeback(mm_struct *mm, vm_area_t *vma, uintptr_t from, uintptr_t to){
    if(!mm || !mm->pgd || !vma || !vma->vm_anon)return;
    if(from < vma->vm_start)from = vma->vm_start;
    if(to > vma->vm_end)to = vma->vm_end;
    if(from >= to)return;
    uint64_t fsz = AnonMemFdSize(vma->vm_anon);
    for(uintptr_t va = from & PAGE_MASK; va < to; va += PAGE_SIZE){
        uint64_t *pte = (uint64_t*)get_pte((uintptr_t)mm->pgd, va, 0, 0);
        if(!pte || !pte_is_present(*pte))continue;
        uintptr_t pa = pte_get_paddr(*pte);
        if(!pa)continue;
        uint64_t off = vma->vm_anon_off + (va - vma->vm_start);
        if(off >= fsz)continue;
        uint64_t want = fsz - off;
        if(want > PAGE_SIZE)want = PAGE_SIZE;
        if(AnonSeek(vma->vm_anon, (int64_t)off, SEEK_SET) < 0)continue;
        AnonWrite(vma->vm_anon, (void*)PHYS_TO_VIRT(pa), want);
    }
}

void vmm_sync_file(mm_struct *mm, struct fs_file *ff){
    if(!mm || !ff || !ff->inode)return;
    vm_area_t *vma;
    list_for_each_entry(vma, &mm->mmap, vm_list){
        if(!vma->vm_file || !vma->vm_file->ff)continue;
        if(vma->vm_file->ff->inode != ff->inode)continue;
        vmm_file_writeback(mm, vma, vma->vm_start, vma->vm_end);
    }
}

void vmm_msync(mm_struct *mm, uintptr_t start, uintptr_t end){
    if(!mm || start >= end)return;
    vm_area_t *vma;
    list_for_each_entry(vma, &mm->mmap, vm_list){
        if(vma->vm_end <= start || vma->vm_start >= end)continue;
        vmm_file_writeback(mm, vma, start, end);
        vmm_anon_writeback(mm, vma, start, end);
    }
}

mm_struct* vmm_create_address_space(void){
    uintptr_t mms_phys = (uintptr_t)Pmm_Malloc(1);
    if(!mms_phys)return NULL;
    uintptr_t mms_addr = PHYS_TO_VIRT(mms_phys);
    mm_struct* mm = (mm_struct*)mms_addr;
    memset(mm, 0, sizeof(mm_struct));
    //分配PML4
    uintptr_t pml4_phys = (uintptr_t)Pmm_Malloc(1);
    if(!pml4_phys){
        Pmm_Free((void*)VIRT_TO_PHYS(mms_addr),1);
        return NULL;
    }
    uintptr_t* pml4 = (uintptr_t*)PHYS_TO_VIRT(pml4_phys);
    memset(pml4,0,PAGE_SIZE);
    //复制内核高半区映射
    uintptr_t* kernel_pml4 = (uintptr_t*)PHYS_TO_VIRT((uintptr_t)KERNEL_PML4);
    for(int i = 256;i < 512;i++)pml4[i] = kernel_pml4[i];
    //初始化结构体
    mm->pgd = (pml4_t*)pml4_phys;//保存物理地址，用于加载 CR3
    mm->mm_users = 1;//当前任务
    mm->mm_count = 1;//初始引用计数
    spin_lock_init(&mm->mm_lock);
    mm->mmap.next = &mm->mmap;
    mm->mmap.prev = &mm->mmap;
    mm->mmap_cache = NULL;
    //设置用户空间布局
    mm->start_code = 0x400000;
    mm->end_code   = 0x400000;
    mm->start_data = 0x600000;
    mm->end_data   = 0x600000;
    mm->start_brk  = 0x700000;
    mm->brk        = 0x700000;
    mm->start_stack = 0x7FFFFFFFF000ULL;
    mm->mmap_hint = USER_MMAP_BASE;
    mm->total_vm = 0;
    mm->rss = 0;
    return mm;
}

void mmget(mm_struct *mm){
    if (!mm) return;
    spin_lock(&mm->mm_lock);
    mm->mm_count++;
    spin_unlock(&mm->mm_lock);
}

//共享地址空间时增加用户计数与引用计数
void mmget_users(mm_struct *mm){
    if (!mm) return;
    spin_lock(&mm->mm_lock);
    mm->mm_users++;
    mm->mm_count++;
    spin_unlock(&mm->mm_lock);
}

//减少mm_count，归零时释放地址空间
static void mmdrop(mm_struct *mm) {
    if (!mm) return;
    spin_lock(&mm->mm_lock);
    if (--mm->mm_count == 0) {
        spin_unlock(&mm->mm_lock);
        vmm_destroy_address_space(mm);
        return;
    }
    spin_unlock(&mm->mm_lock);
}

void mmput(mm_struct *mm){
    if (!mm) return;
    spin_lock(&mm->mm_lock);
    if (mm->mm_users > 0)mm->mm_users--;//减少用户计数
    //如果还有用户，直接返回
    if (mm->mm_users > 0) {
        spin_unlock(&mm->mm_lock);
        return;
    }
    spin_unlock(&mm->mm_lock);
    mmdrop(mm);
}

//递归释放用户空间页表
static void vmm_free_user_pagetable(uint64_t table_phys, int level) {
    if (!table_phys) return;
    if (!Pmm_PhysAllocated((uintptr_t)table_phys)) {
        printk(PRINTK_ERR"vmm: free bogus page table page %llx (level=%d)", table_phys, level);
        return;
    }
    uint64_t *table = (uint64_t*)PHYS_TO_VIRT(table_phys);
    for(int i = 0; i < 512; i++) {
        uint64_t entry = table[i];
        if (!(entry & PTE_PRESENT)) continue;
        uint64_t child_phys = pte_get_paddr(entry);
        if (!child_phys) continue;
        if (level < 3 && !(entry & PTE_HUGE)) {
            vmm_free_user_pagetable(child_phys, level + 1);
        } else if (Pmm_PhysAllocated((uintptr_t)child_phys)) {
            if(!(entry & PTE_SHARED_FILE))Pmm_Free((void*)child_phys, 1);//共享文件页由缓存回收
        }
    }
    Pmm_Free((void*)table_phys, 1);
}

static _Bool mm_vma_list_sane(mm_struct *mm);

void vmm_destroy_address_space(mm_struct *mm){
    if (!mm) return;
    if (!Pmm_PhysAllocated(VIRT_TO_PHYS(mm))) {
        printk(PRINTK_ERR"vmm: destroy bogus mm %llx", (uint64_t)(uintptr_t)mm);
        return;
    }
    if(mm->pgd) {
        if (!Pmm_PhysAllocated((uintptr_t)mm->pgd)) {
            printk(PRINTK_ERR"vmm: bogus pgd %llx", (uint64_t)mm->pgd);
            mm->pgd = NULL;
        }
    }
    //销毁前先把文件映射的脏页写回,再回收VMA
    if(mm->pgd && mm_vma_list_sane(mm)){
        vm_area_t *vma, *tmp;
        list_for_each_entry_safe(vma, tmp, &mm->mmap, vm_list){
            if(vma->vm_file){
                vmm_file_writeback(mm, vma, vma->vm_start, vma->vm_end);
                vmm_file_shared_unref_vma(vma, vma->vm_start, vma->vm_end);
            }
            if(vma->vm_anon)vmm_anon_writeback(mm, vma, vma->vm_start, vma->vm_end);
            list_del(&vma->vm_list);
            if(vma->vm_file)vmm_file_put(vma->vm_file);
            if(vma->vm_anon)AnonPut(vma->vm_anon);
            Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)vma), 1);
        }
        mm->mmap.next = &mm->mmap;
        mm->mmap.prev = &mm->mmap;
        mm->mmap_cache = NULL;
        mm->total_vm = 0;
    }
    if(mm->pgd) {
        uintptr_t *pml4 = (uintptr_t*)PHYS_TO_VIRT(mm->pgd);
        //遍历用户空间
        for(int i = 0; i < 256; i++) {
            uintptr_t entry = pml4[i];
            if(!(entry & PTE_PRESENT))continue;//检查页是否存在
            uint64_t pdpt_phys = pte_get_paddr(entry);//获取PDPT
            vmm_free_user_pagetable(pdpt_phys, 1);//递归释放PDPT及其子页表
            pml4[i] = 0;//清除PML4表项
        }
        //释放 PML4 页本身
        Pmm_Free((void*)mm->pgd, 1);
        mm->pgd = NULL;
    }
    Pmm_Free((void*)VIRT_TO_PHYS(mm),1);//释放mm_struct本身
}

static void pte_set_cow(uint64_t *pte) {
    if (!pte || !(*pte & PTE_PRESENT)) return;
    *pte &= ~PTE_WRITABLE;
    *pte |= PTE_COW;
}
static void pte_clear_cow(uint64_t *pte) {
    if (!pte) return;
    *pte &= ~PTE_COW;
    *pte |= PTE_WRITABLE;
}
static int pte_is_cow(uint64_t pte) {
    return (pte & PTE_COW) != 0;
}
//递归复制页表（COW）
static void vmm_clone_pagetable(uintptr_t src_table, uintptr_t dst_table, int level) {
    uintptr_t *src_virt = (uintptr_t*)PHYS_TO_VIRT(src_table);
    uintptr_t *dst_virt = (uintptr_t*)PHYS_TO_VIRT(dst_table);
    for (int i = 0; i < 512; i++) {
        uintptr_t entry = src_virt[i];
        if (!(entry & PTE_PRESENT)) continue;
        uintptr_t child_phys = pte_get_paddr(entry);
        uint64_t flags = entry & (0xFFFULL | PTE_NO_EXECUTE);
        if (level < 3 && !(entry & PTE_HUGE)) {
            uintptr_t new_child_phys = (uintptr_t)Pmm_Malloc(1);
            if (!new_child_phys)return;
            uintptr_t *new_child_virt = (uintptr_t*)PHYS_TO_VIRT(new_child_phys);
            memset(new_child_virt, 0, PAGE_SIZE);
            vmm_clone_pagetable(child_phys, new_child_phys, level + 1);
            dst_virt[i] = new_child_phys | (flags & (PTE_PRESENT | PTE_WRITABLE | PTE_USER));
        } else {
            if(entry & PTE_SHARED_FILE){
                dst_virt[i] = entry;
                fp_ref_page(child_phys);
            }else{
                Pmm_RefInc((void*)child_phys);
                src_virt[i] = child_phys | (flags & ~PTE_WRITABLE) | PTE_COW;
                dst_virt[i] = child_phys | (flags & ~PTE_WRITABLE) | PTE_COW;
            }
        }
    }
}
//创建一个VMA结构体
static vm_area_t* vma_create(mm_struct *mm, uintptr_t start, uintptr_t end, uint64_t flags) {
    if(!mm || start >= end) return NULL;
    uintptr_t vma_paddr = (uintptr_t)Pmm_Malloc(1);
    if(!vma_paddr) {
        printk("[VMM] Failed to allocate VMA\n");
        return NULL;
    }
    vm_area_t *vma = (vm_area_t*)PHYS_TO_VIRT(vma_paddr);
    memset(vma, 0, sizeof(vm_area_t));
    vma->vm_start = start;
    vma->vm_end = end;
    vma->vm_flags = flags;
    vma->vm_page_count = (end - start) / PAGE_SIZE;
    vma->vm_mm = mm;
    return vma;
}
//链表中每个VMA页都必须还是已分配状态
static _Bool mm_vma_list_sane(mm_struct *mm) {
    vm_area_t *chk;
    list_for_each_entry(chk, &mm->mmap, vm_list) {
        if(!Pmm_PhysAllocated(VIRT_TO_PHYS((uintptr_t)chk))){
            printk(PRINTK_ERR"vmm: bogus vma %p in mm %p", (void*)chk, (void*)mm);
            return false;
        }
    }
    return true;
}

//将VMA插入mm_struct的VMA链表
static void vma_insert(mm_struct *mm, vm_area_t *vma) {
    if (!mm || !vma) return;
    spin_lock(&mm->mm_lock);
    //插入前先自检: 链表里出现已释放的VMA说明物理页被重复分配, 此时再遍历会踩野指针
    if(!mm_vma_list_sane(mm)) {
        spin_unlock(&mm->mm_lock);
        return;
    }
    struct list_node *pos;
    vm_area_t *cur;
    _Bool inserted = false;
    list_for_each_entry(cur, &mm->mmap, vm_list) {
        if(cur->vm_start > vma->vm_start) {
            list_add_tail(&vma->vm_list, &cur->vm_list);
            inserted = true;
            break;
        }
    }
    if(!inserted) {
        list_add_tail(&vma->vm_list, &mm->mmap);
    }
    mm->mmap_cache = vma;
    mm->total_vm += vma->vm_page_count;
    spin_unlock(&mm->mm_lock);
}
//克隆一个VMA（COW）
static vm_area_t* vma_clone(vm_area_t *src_vma, mm_struct *dst_mm) {
    if(!src_vma || !dst_mm)return NULL;
    //分配新的VMA
    uintptr_t vma_paddr = (uintptr_t)Pmm_Malloc(1);
    if(!vma_paddr)return NULL;
    vm_area_t *dst_vma = (vm_area_t*)PHYS_TO_VIRT(vma_paddr);
    memcpy(dst_vma, src_vma, sizeof(vm_area_t));
    dst_vma->vm_mm = dst_mm;//更新VMA的mm指向
    if(dst_vma->vm_file)vmm_file_get(dst_vma->vm_file);//父子共用同一份打开描述
    if(dst_vma->vm_anon)AnonGet(dst_vma->vm_anon);
    //重置链表节点
    dst_vma->vm_list.prev = NULL;
    dst_vma->vm_list.next = NULL;
    return dst_vma;
}
//return NULL;
static int vma_clone_range(mm_struct *src_mm, mm_struct *dst_mm) {
    if (!src_mm || !dst_mm) return -1;
    vm_area_t *src_vma;
    int count = 0;
    //遍历源VMA链表
    list_for_each_entry(src_vma, &src_mm->mmap, vm_list) {
        //克隆每个VMA
        vm_area_t *dst_vma = vma_clone(src_vma, dst_mm);
        if (!dst_vma)return -1;
        vma_insert(dst_mm, dst_vma);//插入目标VMA链表
        count++;
    }
    return 0;
}

mm_struct* vmm_clone_address_space(mm_struct *src_mm){
    if (!src_mm || !src_mm->pgd) return NULL;
    //创建新的mm_struct
    mm_struct *dst_mm = vmm_create_address_space();
    if (!dst_mm)return NULL;
    //复制父进程的用户空间
    uintptr_t *src_pml4 = (uintptr_t*)PHYS_TO_VIRT((uintptr_t)src_mm->pgd);
    uintptr_t *dst_pml4 = (uintptr_t*)PHYS_TO_VIRT((uintptr_t)dst_mm->pgd);
    for(int i = 0; i < 256; i++) {
        uintptr_t entry = src_pml4[i];
        if(!(entry & PTE_PRESENT)) continue;
        uintptr_t child_phys = pte_get_paddr(entry);
        uint64_t flags = entry & 0xFFFULL;
        //分配新的PDPT页
        uintptr_t new_pdpt_phys = (uintptr_t)Pmm_Malloc(1);
        if(!new_pdpt_phys) {
            vmm_destroy_address_space(dst_mm);
            return NULL;
        }
        uintptr_t *new_pdpt_virt = (uintptr_t*)PHYS_TO_VIRT(new_pdpt_phys);
        memset(new_pdpt_virt, 0, PAGE_SIZE);
        vmm_clone_pagetable(child_phys, new_pdpt_phys, 1);//递归克隆
        dst_pml4[i] = new_pdpt_phys | (flags & (PTE_PRESENT | PTE_WRITABLE | PTE_USER));
    }
    //复制父进程的元数据
    dst_mm->start_code = src_mm->start_code;
    dst_mm->end_code   = src_mm->end_code;
    dst_mm->start_data = src_mm->start_data;
    dst_mm->end_data   = src_mm->end_data;
    dst_mm->start_brk  = src_mm->start_brk;
    dst_mm->brk        = src_mm->brk;
    dst_mm->start_stack = src_mm->start_stack;
    dst_mm->rss        = src_mm->rss;
    //复制VMA链表
    if (vma_clone_range(src_mm, dst_mm) != 0) {
        vmm_destroy_address_space(dst_mm);
        return NULL;
    }
	//刷新TLB
	set_cr3(get_cr3());
	return dst_mm;
}

vm_area_t* find_vma(mm_struct *mm, uintptr_t addr) {
    if (!mm || list_empty(&mm->mmap)) return NULL;
    if (mm->mmap_cache) {
        vm_area_t *cached = mm->mmap_cache;
        if (addr >= cached->vm_start && addr < cached->vm_end) {
            return cached;
        }
    }
    vm_area_t *vma;
    list_for_each_entry(vma, &mm->mmap, vm_list) {
        if (addr < vma->vm_end) {
            if (addr >= vma->vm_start) {
                mm->mmap_cache = vma;
                return vma;
            }
            return NULL;
        }
    }
    return NULL;
}

uintptr_t vmm_find_gap(mm_struct *mm, uintptr_t hint, uint64_t bytes){
    if(!mm || !bytes)return 0;
    bytes = (bytes + PAGE_SIZE - 1) & PAGE_MASK;
    uintptr_t start = hint & PAGE_MASK;
    if(start < USER_MMAP_BASE)start = USER_MMAP_BASE;
    uintptr_t limit = (mm->start_stack > 0x20000000ULL) ? (mm->start_stack - 0x10000000ULL) : USER_VADDR_MAX;
    for(int iter = 0; iter < 8192; iter++){
        if(start + bytes > limit)return 0;
        vm_area_t *hit = NULL;
        vm_area_t *vma;
        list_for_each_entry(vma, &mm->mmap, vm_list){
            if(vma->vm_end <= start)continue;
            if(vma->vm_start >= start + bytes)break;
            hit = vma;
            break;
        }
        if(!hit)return start;//这里是空洞
        start = (hit->vm_end + PAGE_SIZE - 1) & PAGE_MASK;//跳过该映射继续找
    }
    return 0;
}

//[start,end)是否与已有VMA重叠
int vmm_range_overlap(mm_struct *mm, uintptr_t start, uintptr_t end){
    if(!mm || start >= end)return 0;
    vm_area_t *vma;
    list_for_each_entry(vma, &mm->mmap, vm_list){
        if(vma->vm_end <= start)continue;
        if(vma->vm_start >= end)break;
        return 1;
    }
    return 0;
}

//映射一段匿名内存(0成功/-1失败)
int vmm_mmap_ex(mm_struct *mm, uintptr_t vaddr, uint64_t length, uint64_t flags,_Bool zero) {
    if (!mm || !length) return -1;
    vaddr &= PAGE_MASK;
    uint64_t pages = (length + PAGE_SIZE - 1) / PAGE_SIZE;
    //拒绝覆盖已有映射
    for (uint64_t i = 0; i < pages; i++) {
        uintptr_t *pte = (uintptr_t*)get_pte((uintptr_t)mm->pgd, vaddr + i * PAGE_SIZE, 0, 0);
        if (pte && pte_is_present(*pte)) return -1;
    }
    vm_area_t *vma = vma_create(mm, vaddr, vaddr + pages * PAGE_SIZE, flags);
    if (!vma) return -1;
    for (uint64_t i = 0; i < pages; i++) {
        void *pa = Pmm_Malloc(1);
        if (!pa) return -1;
        if (zero)memset((void*)PHYS_TO_VIRT((uintptr_t)pa), 0, PAGE_SIZE);
        uint64_t pte_flags = PTE_PRESENT | PTE_USER;
        if (flags & VM_WRITE) pte_flags |= PTE_WRITABLE;
        if (!(flags & VM_EXEC) && cpu_nx_enabled) pte_flags |= PTE_NO_EXECUTE;
        if (vmm_map_page((uintptr_t)mm->pgd, vaddr + i * PAGE_SIZE, (uintptr_t)pa, pte_flags) != 0) {
            Pmm_Free(pa, 1);
            return -1;
        }
        mm->rss++;
    }
    vma_insert(mm, vma);
    return 0;
}

int vmm_mmap(mm_struct *mm, uintptr_t vaddr, uint64_t length, uint64_t flags) {
    return vmm_mmap_ex(mm, vaddr, length, flags, true);
}

//只建 VMA 不分配物理页
int vmm_mmap_vma(mm_struct *mm, uintptr_t vaddr, uint64_t length, uint64_t flags) {
    if (!mm || !length) return -1;
    vaddr &= PAGE_MASK;
    uint64_t pages = (length + PAGE_SIZE - 1) / PAGE_SIZE;
    for (uint64_t i = 0; i < pages; i++) {
        uintptr_t *pte = (uintptr_t*)get_pte((uintptr_t)mm->pgd, vaddr + i * PAGE_SIZE, 0, 0);
        if (pte && pte_is_present(*pte)) return -1;
    }
    vm_area_t *vma = vma_create(mm, vaddr, vaddr + pages * PAGE_SIZE, flags);
    if (!vma) return -1;
    vma_insert(mm, vma);
    return 0;
}

int vmm_map_user_page(mm_struct *mm, uintptr_t vaddr, uintptr_t paddr, uint64_t flags) {
    if (!mm || !mm->pgd) return -1;
    vaddr &= PAGE_MASK;
    uint64_t *table = (uint64_t*)PHYS_TO_VIRT((uintptr_t)mm->pgd);
    //遍历并分配中间页表（PML4→PDPT→PD）
    for (int level = 0; level < 3; level++) {
        int index = (int)((vaddr >> (39 - level * 9)) & 0x1FF);
        uint64_t entry = table[index];
        if (!(entry & PTE_PRESENT)) {
            uintptr_t new_phys = (uintptr_t)Pmm_Malloc(1);
            if (!new_phys) return -1;
            uint64_t *new_table = (uint64_t*)PHYS_TO_VIRT(new_phys);
            memset(new_table, 0, PAGE_SIZE);
            table[index] = new_phys | PTE_PRESENT | PTE_WRITABLE | PTE_USER;
            entry = table[index];
        }
        if (entry & PTE_HUGE) return -1;//不支持大页
        table = (uint64_t*)PHYS_TO_VIRT(pte_get_paddr(entry));
    }
    //设置叶子 PTE
    int index = (int)PT_INDEX(vaddr);
    table[index] = (paddr & PAGE_MASK) | flags;
    __asm__ volatile("invlpg (%0)" : : "r"(vaddr) : "memory");
    return 0;
}

//取消一段用户内存映射并释放物理页
int vmm_munmap(mm_struct *mm, uintptr_t vaddr, uint64_t length){
    if(!mm || !length)return -1;
    uintptr_t start = vaddr & PAGE_MASK;
    uintptr_t end = (vaddr + length + PAGE_SIZE - 1) & PAGE_MASK;
    uint64_t pages = (end - start) / PAGE_SIZE;
    _Bool sane = mm_vma_list_sane(mm);
    if(!sane)return -1;//链表已损坏时不能先释放物理页再跳过VMA删除
    //拆掉之前先把这一段的文件映射脏页写回
    if(sane){
        vm_area_t *w;
        list_for_each_entry(w, &mm->mmap, vm_list){
            if(w->vm_end <= start || w->vm_start >= end)continue;
            if(w->vm_file)vmm_file_writeback(mm,w,start,end);
            if(w->vm_anon)vmm_anon_writeback(mm,w,start,end);
        }
    }
    //解除映射并释放物理页
    for(uint64_t i = 0; i < pages; i++){
        uintptr_t va = start + i * PAGE_SIZE;
        vm_area_t *ov = find_vma(mm, va);
        uint64_t *pte = (uint64_t*)get_pte((uintptr_t)mm->pgd, va, 0, 0);
        _Bool shared = (pte && pte_is_present(*pte) && (*pte & PTE_SHARED_FILE)) ? true : false;
        uintptr_t pa = 0;
        if(vmm_unmap_page((uintptr_t)mm->pgd, va, &pa) == 0){
            if(pa){
                if(shared && ov && ov->vm_file && ov->vm_file->ff && ov->vm_file->ff->inode)fp_unref(ov->vm_file->ff->inode,ov->vm_pgoff + (va - ov->vm_start) / PAGE_SIZE);
                else if(!shared)
                    Pmm_Free((void*)pa, 1);
                if(mm->rss > 0)mm->rss--;
            }
        }
    }
    //拆分/删除覆盖该范围的VMA
    if(!sane)return -1;//链表已损坏,不再遍历
    vm_area_t *vma, *tmp;
    list_for_each_entry_safe(vma, tmp, &mm->mmap, vm_list) {
        if (vma->vm_end <= start || vma->vm_start >= end)continue;
        uintptr_t vstart = vma->vm_start;
        //如果完全包含，删除整个VMA
        if (vma->vm_start >= start && vma->vm_end <= end) {
            list_del(&vma->vm_list);
            mm->total_vm -= vma->vm_page_count;
            if(vma->vm_file)vmm_file_put(vma->vm_file);
            if(vma->vm_anon)AnonPut(vma->vm_anon);
            Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)vma), 1);
        //VMA完全包含munmap范围，拆成左右两段
        }else if(vma->vm_start < start && vma->vm_end > end){
            vm_area_t *right = vma_create(mm, end, vma->vm_end, vma->vm_flags);
            if(!right)return -1;
            //右半段要接着共享同一份文件描述,页偏移跟着右移
            if(vma->vm_file){
                right->vm_file  = vmm_file_get(vma->vm_file);
                right->vm_pgoff = vma->vm_pgoff + (end - vstart) / PAGE_SIZE;
            }
            if(vma->vm_anon){
                right->vm_anon = vma->vm_anon;
                right->vm_anon_off = vma->vm_anon_off + (end - vstart);
                AnonGet(right->vm_anon);
            }
            uint64_t removed = (end - start) / PAGE_SIZE;
            vma->vm_end = start;
            vma->vm_page_count = (start - vma->vm_start) / PAGE_SIZE;
            mm->total_vm -= removed;
            vma_insert(mm, right);
        //右重叠，截断VMA右端
        }else if(vma->vm_start < start){
            uint64_t orig = vma->vm_page_count;
            vma->vm_end = start;
            vma->vm_page_count = (start - vma->vm_start) / PAGE_SIZE;
            mm->total_vm -= orig - vma->vm_page_count;
        //左重叠，截断VMA左端
        }else{
            uint64_t orig = vma->vm_page_count;
            vma->vm_start = end;
            vma->vm_page_count = (vma->vm_end - end) / PAGE_SIZE;
            mm->total_vm -= orig - vma->vm_page_count;
            if(vma->vm_file)vma->vm_pgoff += (end - vstart) / PAGE_SIZE;
            if(vma->vm_anon)vma->vm_anon_off += (end - vstart);
        }
    }
    mm->mmap_cache = NULL;
    return 0;
}

//修改一段用户内存的访问权限
#define VM_PROT_MASK ((uint64_t)(VM_READ | VM_WRITE | VM_EXEC))
static inline uint64_t vm_flags_apply(uint64_t old, uint64_t prot){
    return (old & ~VM_PROT_MASK) | (prot & VM_PROT_MASK);
}
int vmm_mprotect(mm_struct *mm, uintptr_t vaddr, uint64_t length, uint64_t prot) {
    if (!mm || !length) return -1;
    uintptr_t start = vaddr & PAGE_MASK;
    uintptr_t end = (vaddr + length + PAGE_SIZE - 1) & PAGE_MASK;
    uint64_t pages = (end - start) / PAGE_SIZE;
    //逐页修改权限
    for (uint64_t i = 0; i < pages; i++) {
        uintptr_t va = start + i * PAGE_SIZE;
        uint64_t *pte = (uint64_t*)get_pte((uintptr_t)mm->pgd, va, 0, 0);
        if (!pte || !pte_is_present(*pte)) continue;//尚未映射的页只更新VMA权限
        if (*pte & PTE_HUGE) continue;//大页项不改写,否则会变成指向4K页的中间项(保留位)
        uintptr_t paddr = pte_get_paddr(*pte);
        uint64_t keep = *pte & (PTE_COW | PTE_GLOBAL | PTE_SHARED_FILE);
        uint64_t pte_flags = PTE_PRESENT | PTE_USER;
        if (prot & VM_WRITE) pte_flags |= PTE_WRITABLE;
        if (!(prot & VM_EXEC) && cpu_nx_enabled) pte_flags |= PTE_NO_EXECUTE;
        if ((keep & PTE_COW) && (prot & VM_WRITE)) pte_flags &= ~PTE_WRITABLE;
        //私有文件映射的共享页不能直接放开写, 写时要走复制
        if ((keep & PTE_SHARED_FILE) && (prot & VM_WRITE)){
            vm_area_t *pv = find_vma(mm, va);
            if(pv && pv->vm_file && !(pv->vm_flags & VM_SHARED))pte_flags &= ~PTE_WRITABLE;
        }
        *pte = paddr | pte_flags | keep;
        __asm__ volatile("invlpg (%0)" : : "r"(va) : "memory");
    }
    //拆分/更新VMA
    vm_area_t *vma, *tmp;
    mm->mmap_cache = NULL;
    list_for_each_entry_safe(vma, tmp, &mm->mmap, vm_list) {
        if (vma->vm_end <= start || vma->vm_start >= end) continue;//无重叠
        uintptr_t vstart = vma->vm_start;
        if (!(prot & VM_WRITE) && (vma->vm_flags & VM_WRITE) && vma->vm_file)vmm_file_writeback(mm, vma, start, end);//去掉写权限前先把脏页写回
        if (!(prot & VM_WRITE) && (vma->vm_flags & VM_WRITE) && vma->vm_anon)vmm_anon_writeback(mm, vma, start, end);
        if (vma->vm_start >= start && vma->vm_end <= end) {
            //完全包含: 整个VMA改权限
            vma->vm_flags = vm_flags_apply(vma->vm_flags, prot);
        } else if (vma->vm_start < start && vma->vm_end > end) {
            //VMA完全包含mprotect范围: 拆成3段
            uint64_t old = vma->vm_flags;
            vm_area_t *mid = vma_create(mm, start, end, vm_flags_apply(old, prot));
            vm_area_t *right = vma_create(mm, end, vma->vm_end, old);
            if (!mid || !right) return -1;
            if(vma->vm_file){
                mid->vm_file    = vmm_file_get(vma->vm_file);
                mid->vm_pgoff   = vma->vm_pgoff + (start - vstart) / PAGE_SIZE;
                right->vm_file  = vmm_file_get(vma->vm_file);
                right->vm_pgoff = vma->vm_pgoff + (end - vstart) / PAGE_SIZE;
            }
            if(vma->vm_anon){
                mid->vm_anon = vma->vm_anon;
                mid->vm_anon_off = vma->vm_anon_off + (start - vstart);
                AnonGet(mid->vm_anon);
                right->vm_anon = vma->vm_anon;
                right->vm_anon_off = vma->vm_anon_off + (end - vstart);
                AnonGet(right->vm_anon);
            }
            vma->vm_end = start;//左段保留原flags
            vma_insert(mm, mid);
            vma_insert(mm, right);
        } else if (vma->vm_start < start) {
            //右重叠
            uint64_t old = vma->vm_flags;
            vm_area_t *right = vma_create(mm, start, vma->vm_end, vm_flags_apply(old, prot));
            if (!right) return -1;
            if (vma->vm_file) {
                right->vm_file  = vmm_file_get(vma->vm_file);
                right->vm_pgoff = vma->vm_pgoff + (start - vstart) / PAGE_SIZE;
            }
            if(vma->vm_anon){
                right->vm_anon = vma->vm_anon;
                right->vm_anon_off = vma->vm_anon_off + (start - vstart);
                AnonGet(right->vm_anon);
            }
            vma->vm_end = start;
            vma_insert(mm, right);
        } else {
            //左重叠
            uint64_t old = vma->vm_flags;
            vm_area_t *right = vma_create(mm, end, vma->vm_end, old);
            if (!right) return -1;
            if (vma->vm_file) {
                right->vm_file  = vmm_file_get(vma->vm_file);
                right->vm_pgoff = vma->vm_pgoff + (end - vstart) / PAGE_SIZE;
            }
            if(vma->vm_anon){
                right->vm_anon = vma->vm_anon;
                right->vm_anon_off = vma->vm_anon_off + (end - vstart);
                AnonGet(right->vm_anon);
            }
            vma->vm_end = end;
            vma->vm_flags = vm_flags_apply(vma->vm_flags, prot);
            vma_insert(mm, right);
        }
    }
    return 0;
}