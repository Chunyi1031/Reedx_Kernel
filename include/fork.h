// SPDX-License-Identifier: GPL-2.0-only
/**
 * include/fork.h
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#ifndef _FORK_H_
#define _FORK_H_

#include <syscalls.h>

/**
 * @brief 复制当前进程
 * @return 成功返回子进程 PID，失败返回 -1
 */
pid_t do_fork(void);

/**
 * @brief 复制当前进程
 * @param flags clone(2) 标志位(CLONE_VM/CLONE_THREAD/CLONE_SETTLS/...)
 * @param child_stack 子进程用户栈顶
 * @param ptid CLONE_PARENT_SETTID时写回子进程tid的地址
 * @param ctid CLONE_CHILD_CLEARTID时线程退出要清零并唤醒的地址
 * @param tls 子进程FS段基址
 * @return 成功返回子进程PID，失败返回-1
 */
pid_t do_fork_ex(uint64_t flags, uintptr_t child_stack, uintptr_t ptid, uintptr_t ctid, uint64_t tls);

long sys_clone(long flags, long child_stack, long ptid, long ctid, long tls, long a6);

/**
 * @brief 系统调用fork处理函数
 * @return 父进程返回子进程PID，子进程返回 0
 */
long sys_fork(long a, long b, long c, long a4, long a5, long a6);

/**
 * @brief 系统调用vfork处理函数
 * @return 父进程返回子进程PID，子进程返回 0
 */
long sys_vfork(long a, long b, long c, long a4, long a5, long a6);

#endif
