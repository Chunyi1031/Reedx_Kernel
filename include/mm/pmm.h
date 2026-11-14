// SPDX-License-Identifier: GPL-2.0-only
/**
 * include/mm/pmm.h
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 * PMM-物理内存管理器
 */
#ifndef _MEMORY_PHYICAL_MM_H_
#define _MEMORY_PHYICAL_MM_H_

#include <klib.h>
#include <mm/EfiMemDesc.h>
#include <mm/bitmap.h>

//物理内存管理(PMemory)函数定义
typedef struct OS_MEMORY_DESCRIPTOR{
    uint64_t Address;
    uint64_t PageSize;
    bitmap_t bitmap;
    uint32_t *refs;//每页引用计数(COW共享页保护)
}OS_MEMORY_DESCRIPTOR;

enum MemType {
    PMM_FREE = false,
    PMM_USED = true,
};

#define PAGE_SIZE 4096
#define PAGE_SHIFT 12

extern OS_MEMORY_DESCRIPTOR* MemDescAddr;//内存描述符起始地址
extern int MemDescNum;//内存描述符数量
extern uint64_t MemDescSize;//内存描述符大小

UEFI_MEMORY_DESCRIPTOR* AnalysisMemoryMap(const uint32_t num);

int Init_Physical_Memory_Manager();//初始化物理内存管理器
void* Pmm_MallocVirt(int pages);//分配并直接转成内核虚拟地址
uint64_t GetMemoryTotalSize();
uint64_t PmmFreeSize(void);//当前空闲的物理内存字节数
_Bool Pmm_PhysAllocated(uintptr_t phys);//该物理页是否属于可用内存且已分配
/**
 * @brief 物理内存内存分配
 * @param pages 申请的页数
 * @return 返回分配的物理内存地址
 */
void* Pmm_Malloc(int pages);
void Pmm_RefInc(void* addr);//增加物理页引用计数
/**
 * @brief 物理内存回收(引用计数-1,归零才真正释放)
 * @param addr 要回收的物理内存地址
 * @param pages 要回收的页数
 */
void Pmm_Free(void* addr,int pages);
void PmmSwitchToHigh(void);//将PMM描述符/位图指针切换为高半地址

#endif