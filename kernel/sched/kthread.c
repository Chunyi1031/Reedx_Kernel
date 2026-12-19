// SPDX-License-Identifier: GPL-2.0-only
/**
 * kernel/sched/kthread.c
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#include <task.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <idt.h>

task_struct* CreateKernelThread(void (*entry)(void),uint64_t stack_size,const char* name) {
    //参数检查
    if(!entry || stack_size == 0)return NULL;
    //分配任务结构体
    task_struct* task = (task_struct*)Pmm_MallocVirt(TASK_STRUCT_PAGES);
    if(!task)return NULL;
    memset(task,0,TASK_STRUCT_PAGES * 4096);
    task->files = FdTableAlloc();
    if(!task->files){
        Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)task),TASK_STRUCT_PAGES);
        return NULL;
    }
    TaskFpuReset(task);
    //分配栈
    uint32_t stack_pages = ((stack_size + 4095) & ~4095) / 4096;
    stack_size = stack_pages * 4096;
    void* stack = Pmm_MallocVirt(stack_pages);
    if(!stack){
        Pmm_Free((void*)VIRT_TO_PHYS((uintptr_t)task),TASK_STRUCT_PAGES);
        return NULL;
    }
    memset(stack,0,stack_size);
    cli();
    //初始化任务结构体
    task->pid = AllocPid();
    task->tgid = 0;
    task->state = TASK_READY;
    waitq_init(&task->child_wq);
    task->kernel_stack = stack;
    task->stack_size = stack_size;
    strcpy(task->name, name);
    CredRoot(&task->cred);//内核线程以root身份运行
    uint64_t stack_bottom = (uint64_t)stack + stack_size;//计算栈底（高地址）
    //预留18个槽位，并16字节对齐
    uint64_t stack_frame = ((stack_bottom - 18 * 8) & ~15ULL);
    uint64_t *frame = (uint64_t *)stack_frame;
    //初始化栈帧
    memset(frame, 0, 18 * 8);
    frame[15] = 0x202;//rflags
    frame[16] = (uintptr_t)entry;//rip
    frame[17] = (uint64_t)TaskExit;//返回地址
    task->context.rsp = stack_frame;//设置线程上下文的rsp
    TaskListAdd(task);//将任务加入任务链表
    sti();
    return task;
}
