// SPDX-License-Identifier: GPL-2.0-only
/**
 * include/ptrace.h
 *
 * Copyright (C) 2026 Liu Chunyi
 *
 * ptrace(2)常量与接口
 */
#ifndef _PTRACE_H
#define _PTRACE_H

#include <types.h>

//请求号
#define PTRACE_TRACEME        0
#define PTRACE_PEEKTEXT       1
#define PTRACE_PEEKDATA       2
#define PTRACE_PEEKUSER       3
#define PTRACE_POKETEXT       4
#define PTRACE_POKEDATA       5
#define PTRACE_POKEUSER       6
#define PTRACE_CONT           7
#define PTRACE_KILL           8
#define PTRACE_SINGLESTEP     9
#define PTRACE_GETREGS        12
#define PTRACE_SETREGS        13
#define PTRACE_ATTACH         16
#define PTRACE_DETACH         17
#define PTRACE_SYSCALL        24
#define PTRACE_SETOPTIONS     0x4200
#define PTRACE_GETEVENTMSG    0x4201
#define PTRACE_GETSIGINFO     0x4202
#define PTRACE_SETSIGINFO     0x4203
#define PTRACE_GETREGSET      0x4204
#define PTRACE_SETREGSET      0x4205
#define PTRACE_SEIZE          0x4206
#define PTRACE_INTERRUPT      0x4207
#define PTRACE_LISTEN         0x4208
#define PTRACE_GET_SYSCALL_INFO 0x420e

//选项
#define PTRACE_O_TRACESYSGOOD 0x00000001UL
#define PTRACE_O_TRACEEXEC    0x00000010UL
#define PTRACE_O_EXITKILL     0x00100000UL

//NT_PRSTATUS
#define PT_NT_PRSTATUS        1

//停止事件类型
#define PTRACE_EVENT_SYSCALL_ENTRY 1
#define PTRACE_EVENT_SYSCALL_EXIT  2
#define PTRACE_EVENT_EXEC          4
#define PT_EVENT_STOP              128
//带TRACESYSGOOD时的停止信号(SIGTRAP|0x80)
#define PT_SIG_SYSCALL        0x85

//tracee供tracer读取的入口/出口快照
typedef struct ptrace_syscall_info_k {
    uint8_t  op;        //1=入口,2=出口
    uint8_t  pad[3];
    uint32_t arch;
    uint64_t ip;        //用户RIP
    uint64_t sp;        //用户RSP
    union {
        struct { uint64_t nr; uint64_t args[6]; } entry;//入口: 调用号与六个参数
        struct { int64_t rval; uint8_t is_error; } out; //出口: 返回值
    };
} ptrace_syscall_info_k_t;

long sys_ptrace(long request, long pid, long addr, long data, long a5, long a6);//ptrace系统调用
void PtraceExecStop(void);//exec成功后给tracer一个停止事件
void PtraceSyscallEntry(long nr, long a1, long a2, long a3, long a4, long a5, long a6);//系统调用入口钩子
void PtraceSyscallExit(long ret);//系统调用出口钩子
struct task_struct *PtraceFindStopped(pid_t tracer, pid_t pid);//找出处于ptrace停止且尚未上报的跟踪任务
_Bool PtraceHasTracee(pid_t tracer);//该tracer是否还有被跟踪的任务

#endif
