// SPDX-License-Identifier: GPL-2.0-only
/**
 * include/futex.h
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#ifndef _FUTEX_H_
#define _FUTEX_H_

#include <types.h>

void futex_timeout_check(void);//唤醒所有超时的futex等待者
void FutexWakeAddr(uintptr_t uaddr, int nr);//唤醒指定用户地址上的最多nr个等待者

//系统调用: int futex(int *uaddr, int futex_op, int val,
//                    const struct timespec *timeout, int *uaddr2, int val3)
long sys_futex(long uaddr, long futex_op, long val, long timeout, long uaddr2, long val3);

#endif
