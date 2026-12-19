// SPDX-License-Identifier: GPL-2.0-only
/*
 * 由Hermes Agent + DeepSeek-V4-Pro生成
 *
 * include/print.h — 内核日志接口
 * 
 * Copyright (C) 2026 Liu Chunyi
 */

#ifndef _PRINT_H_
#define _PRINT_H_

#include <klib.h>
#include <drives/tty.h>
#include <rtc.h>
#include <serial.h>

int early_printk(const char* fmt, ...);
void print_error(void);
void print_warning(void);
void print_ok(void);

#define PRINTK_TEXT_BUFFER_SIZE  65536  //文本缓冲区大小 (64KB)
#define PRINTK_COUNT_MAX         1024   //最大日志条数

#define PRINTK_EMERG    "<0>"  //系统不可用
#define PRINTK_ALERT    "<1>"  //必须立即处理
#define PRINTK_CRIT     "<2>"  //严重条件
#define PRINTK_ERR      "<3>"  //错误条件
#define PRINTK_WARNING  "<4>"  //警告条件
#define PRINTK_NOTICE   "<5>"  //正常但值得注意
#define PRINTK_INFO     "<6>"  //信息性消息
#define PRINTK_DEBUG    "<7>"  //调试级消息

#define PRINTK_LVL_EMERG    0
#define PRINTK_LVL_ERR      3
#define PRINTK_LVL_WARNING  4
#define PRINTK_LVL_INFO     6
#define PRINTK_LVL_DEBUG    7
#define PRINTK_LVL_NONE     0xFF  //无等级：print_to_console中直接原样输出

//printk的设施号
#define PRINTK_FAC_KERNEL  		0x00  //内核
#define PRINTK_FAC_USER    		0x01  //用户态程序
#define PRINTK_FAC_DRIVER  		0x02  //驱动程序
#define PRINTK_FAC_NET    		0x03  //网络子系统
#define PRINTK_FAC_FS     		0x04  //文件系统
#define PRINTK_FAC_MM     		0x05  //内存管理
#define PRINTK_FAC_SCHED  		0x06  //调度器
#define PRINTK_FAC_IPC    		0x07  //进程间通信
#define PRINTK_FAC_SYSCALL 		0x08  //系统调用
#define PRINTK_FAC_SECURITY 	0x09  //安全子系统
#define PRINTK_FAC_POWER  		0x0A  //电源管理
#define PRINTK_FAC_ACPI   		0x0B  //ACPI
#define PRINTK_FAC_PCI    		0x0C  //PCI总线
#define PRINTK_FAC_USB    		0x0D  //USB子系统
#define PRINTK_FAC_GRAPHICS 	0x0E  //图形子系统
#define PRINTK_FAC_AUDIO  		0x0F  //音频子系统
#define PRINTK_FAC_INPUT  		0x10  //输入子系统
#define PRINTK_FAC_VIRT   		0x11  //虚拟化
#define PRINTK_FAC_OTHER  		0xFF  //其他

//日志条目元数据
typedef struct PRINTK_LOG_INFO {
	uint8_t    level;   //日志级别 (0-7)
	rtc_time_t time;    //记录时刻
	int        start;   //在PRINTK_text_buffer中的字节偏移
	int        length;  //消息长度（不含 '\0'）
	uint8_t    fac;		//设施号
	uint64_t   seq;     //全局递增序号
	uint64_t   usec;    //开机以来的微秒数
} PRINTK_LOG_INFO_t;

extern char*              PRINTK_text_buffer;
extern PRINTK_LOG_INFO_t* PRINTK_log_info;
extern volatile int       PRINTK_in_irq;

int  InitPrintk(void);
int  printk(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void printk_log(int level, const char *msg);//按指定级别写入一段已格式化的文本
int     printk_kmsg_has_new(uint64_t seq);//seq之后是否还有未读日志
uint64_t printk_kmsg_last_seq(void);//当前最大日志序号
int64_t printk_kmsg_read_from(uint64_t *seq, char *buf, int64_t buflen);//读*seq之后的一条记录并前移*seq
int64_t printk_klog_read_all(char *buf, int64_t buflen);//按旧到新导出全部日志
int64_t printk_klog_size(void);//日志缓冲区容量
int64_t printk_klog_unread_size(void);//当前日志条目的文本总字节数
int     printk_klog_count(void);//当前环形缓冲中的日志条数
void    printk_klog_clear(void);//清空全部日志
void print_to_console(int count);
void panic(const char* fmt, ...);

struct exc_frame;
void panic_enter(const char *msg, uint64_t ra) __attribute__((noreturn));//panic汇编入口
void panic_report(struct exc_frame *f, const char *msg) __attribute__((noreturn));//用printk打出消息与整帧寄存器

#endif
