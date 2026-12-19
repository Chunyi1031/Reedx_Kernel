// SPDX-License-Identifier: GPL-2.0-only
/**
 * include/pipe.h
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#ifndef _PIPE_H_
#define _PIPE_H_

#include <klib.h>

struct pipe;//管道对象

int pipeCreate(struct pipe **out, int flags);//创建管道
long pipeRead(struct pipe *p, void *buf, uint64_t len, int nonblock);//读取管道数据
long pipeWrite(struct pipe *p, const void *buf, uint64_t len, int nonblock);//写入数据到管道
int pipeReady(struct pipe *p);//查询管道就绪状态
uint32_t pipeIno(struct pipe *p);//取管道编号
void pipeCloseEnd(struct pipe *p, int is_write);//关闭一端
void pipeForkRef(struct pipe *p, int is_write);//fork时子进程继承该端, 引用计数+1

#endif
