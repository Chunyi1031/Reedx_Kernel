// SPDX-License-Identifier: GPL-2.0-only
/**
 * kernel/print/print.c
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#include <print.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <idt.h>
#include <task.h>
#include <irq.h>
#include <poll.h>


#define USER_PRINTK_LEVEL 2

int early_printk(const char* fmt, ...){
	char buf[256];
	__builtin_va_list args;
	int ret;
	__builtin_va_start(args, fmt);
	ret = vsprintf(buf, fmt, args);
	__builtin_va_end(args);
	TTY_Print(buf, CurrentConsoleStyle.TextColor);
	return ret;
}

void print_error(){
	TTY_PrintChar('[',COLOR_WHITE);
	TTY_Print("ERROR",COLOR_RED);
	TTY_PrintChar(']',COLOR_WHITE);
}
void print_warning(){
	TTY_PrintChar('[',COLOR_WHITE);
	TTY_Print("WARNING",COLOR_YELLOW);
	TTY_PrintChar(']',COLOR_WHITE);
}
void print_ok(){
	TTY_PrintChar('[',COLOR_WHITE);
	TTY_Print("OK",COLOR_GREEN);
	TTY_PrintChar(']',COLOR_WHITE);
}


char* PRINTK_text_buffer = NULL;
PRINTK_LOG_INFO_t* PRINTK_log_info    = NULL;
volatile int PRINTK_in_irq = 0;//中断上下文嵌套计数

//保存中断标志
static inline uint64_t printk_save_irq(void){
	uint64_t f;
	__asm__ volatile("pushfq\n\tpopq %0" : "=r"(f) : : "memory");
	return f;
}

//按保存的标志恢复中断状态
static inline void printk_restore_irq(uint64_t f){
	__asm__ volatile("pushq %0\n\tpopfq" : : "r"(f) : "memory");
}
static int text_pos = 0;//文本缓冲区当前写入位置
static int info_head = 0;//日志信息数组写入索引
static int info_count = 0;//已记录日志条数
static int console_read = 0;//print_to_console已读取条数（从最旧条目起算的偏移）
static uint64_t g_klog_seq = 0;//全局日志序号

//日志级别字符串
static const char *level_strings[] = {
	[PRINTK_LVL_EMERG]     = "EMERG",
	[1]                    = "ALERT",
	[2]                    = "CRIT",
	[PRINTK_LVL_ERR]       = "ERR",
	[PRINTK_LVL_WARNING]   = "WARN",
	[5]                    = "NOTICE",
	[PRINTK_LVL_INFO]      = "INFO",
	[PRINTK_LVL_DEBUG]     = "DEBUG",
};

void task_putlog(){
	TTY_EnableAsync(true);//开启异步输出缓冲
	while(1){
		print_to_console(8);
		TTY_Flush();
		msleep(10);
	}
}

int InitPrintk(){
	int text_pages = (PRINTK_TEXT_BUFFER_SIZE + PAGE_SIZE - 1) / PAGE_SIZE;
	int info_pages = (int)((sizeof(PRINTK_LOG_INFO_t) * PRINTK_COUNT_MAX + PAGE_SIZE - 1) / PAGE_SIZE);
	PRINTK_text_buffer = (char*)Pmm_MallocVirt(text_pages);
	PRINTK_log_info = (PRINTK_LOG_INFO_t*)Pmm_MallocVirt(info_pages);
	if(!PRINTK_text_buffer || !PRINTK_log_info)return 1;
	memset(PRINTK_text_buffer, 0, PRINTK_TEXT_BUFFER_SIZE);
	memset(PRINTK_log_info, 0, sizeof(PRINTK_LOG_INFO_t) * PRINTK_COUNT_MAX);
	text_pos = 0;
	info_head = 0;
	info_count = 0;
	console_read = 0;
	g_klog_seq = 0;
	CreateKernelThread(task_putlog,4096,"[Kernel Log]");
	return 0;
}

//把一条已格式化的文本按给定级别写入环形缓冲区
static void printk_buffer_write(int level, int length, const char *msg,int fac){
	int len, idx;
	PRINTK_LOG_INFO_t *info;
	uint64_t iflags;
	if(!msg || length < 0)return;
	len = length + 1;
	iflags = printk_save_irq();
	cli();
	if (text_pos + len > PRINTK_TEXT_BUFFER_SIZE)text_pos = 0;//文本缓冲区不够时回绕
	//日志数组已满，新条目顶替最旧条目,头部与未打印游标一起前移
	if (info_count >= PRINTK_COUNT_MAX) {
		idx = info_head;
		info_head = (info_head + 1) % PRINTK_COUNT_MAX;
		if (console_read > 0)console_read --;
	}else{
		idx = (info_head + info_count) % PRINTK_COUNT_MAX;
		info_count ++;
	}
	memcpy(&PRINTK_text_buffer[text_pos], msg, (size_t)len);
	info = &PRINTK_log_info[idx];
	info->level = (uint8_t)level;
	rtc_get_local(&info->time);
	info->start = text_pos;
	info->length = length;
	text_pos += len;
	if(((fac <= 0x11) && (fac >= 0x00)) || (fac == PRINTK_FAC_OTHER))info->fac = (uint8_t)fac;
	else info->fac = PRINTK_FAC_KERNEL;
	info->seq = ++ g_klog_seq;
	info->usec = SYSTEM_TimerTicks * 10000ULL;//每tick10ms
	printk_restore_irq(iflags);
	PollWakeAll();//有新日志,唤醒/dev/kmsg等读取者
}

int printk(const char* fmt, ...){
	char buf[256];
	__builtin_va_list args;
	int level = PRINTK_LVL_NONE;
	const char *msg = fmt;
	int ret;
	if (!PRINTK_text_buffer || !PRINTK_log_info)goto fallback;
	//解析,级别前缀
	if (fmt[0] == '<' && fmt[1] >= '0' && fmt[1] <= '7' && fmt[2] == '>') {
		level = fmt[1] - '0';
		msg = fmt + 3;
	}
    //格式化字符
	__builtin_va_start(args, fmt);
	ret = vsprintf(buf, msg, args);
	__builtin_va_end(args);
	printk_buffer_write(level, ret, buf, PRINTK_FAC_KERNEL);
	return ret;
fallback:
    //未初始化时回退到无级别解析的直出
	__builtin_va_start(args, fmt);
	ret = vsprintf(buf, fmt, args);
	__builtin_va_end(args);
	TTY_Print(buf, CurrentConsoleStyle.TextColor);
	return ret;
}

//按指定级别写入一段已格式化的文本
void printk_log(int level, const char *msg){
	if(!msg)return;
	if(!PRINTK_text_buffer || !PRINTK_log_info){
		TTY_Print(msg, CurrentConsoleStyle.TextColor);
		TTY_PrintChar('\n', CurrentConsoleStyle.TextColor);
		return;
	}
	int fac = (level >> 3) & 0xFF;
	level = level & 0x7;
	if(level < 0 || (level > PRINTK_LVL_DEBUG && level != PRINTK_LVL_NONE))level = PRINTK_LVL_INFO;
	printk_buffer_write(level, (int)strlen(msg), msg, fac);
}

//seq之后是否还有未读日志
int printk_kmsg_has_new(uint64_t seq){
	uint64_t iflags = printk_save_irq();
	cli();
	int found = 0;
	if(PRINTK_text_buffer && PRINTK_log_info){
		for(int i = 0;i < info_count;i ++){
			int idx = (info_head + i) % PRINTK_COUNT_MAX;
			if(PRINTK_log_info[idx].seq > seq){ found = 1; break; }
		}
	}
	printk_restore_irq(iflags);
	return found;
}

//把无符号整数按十进制写入*p并前移指针
static void kmsg_putnum(char **p, uint64_t v){
	char t[24];
	int n = 0;
	if(!v)t[n ++] = '0';
	while(v){ t[n ++] = (char)('0' + (int)(v % 10)); v /= 10; }
	while(n)*(*p) ++ = t[-- n];
}

//按指定格式格式化一条记录
static int kmsg_format_one(const PRINTK_LOG_INFO_t *info, char *buf, int64_t buflen, int devkmsg){
	if(!info || !buf || buflen <= 0)return 0;
	int lvl   = info->level;
	int fac   = info->fac;
	int len   = info->length;
	int start = info->start;
	if(len < 0)len = 0;
	if(start < 0 || start + len > PRINTK_TEXT_BUFFER_SIZE)len = 0;
	unsigned sfac = (fac >= 0 && fac <= 0x17) ? (unsigned)fac : (unsigned)PRINTK_FAC_USER;
	uint32_t pri  = (sfac << 3) | ((unsigned)lvl & 7u);
	//构造头部
	char hdr[64];
	char *p = hdr;
	if(devkmsg){
		kmsg_putnum(&p, pri);       *p ++ = ',';
		kmsg_putnum(&p, info->seq); *p ++ = ',';
		kmsg_putnum(&p, info->usec);*p ++ = ',';
		*p ++ = '-'; *p ++ = ';';
	}else{
		*p ++ = '<'; kmsg_putnum(&p, pri); *p ++ = '>';
	}
	int h = (int)(p - hdr);
	if(buflen <= (int64_t)h + 1)return 0;
	//缓冲不足时截断消息体
	int64_t room = buflen - h - 1;
	if(room < 0)room = 0;
	if(len > room)len = (int)room;
	memcpy(buf, hdr, (uint64_t)h);
	if(len > 0)memcpy(buf + h, &PRINTK_text_buffer[start], (uint64_t)len);
	buf[h + len] = '\n';
	return h + len + 1;
}

//读*seq 之后的第一条记录,成功则把*seq前移到该记录序号
int64_t printk_kmsg_read_from(uint64_t *seq, char *buf, int64_t buflen){
	if(!seq || !buf || buflen <= 0)return -EINVAL;
	uint64_t iflags = printk_save_irq();
	cli();
	if(!PRINTK_text_buffer || !PRINTK_log_info){
		printk_restore_irq(iflags);
		return -EAGAIN;
	}
	PRINTK_LOG_INFO_t snap;
	int found = 0;
	for(int i = 0;i < info_count;i ++){
		int idx = (info_head + i) % PRINTK_COUNT_MAX;
		PRINTK_LOG_INFO_t *info = &PRINTK_log_info[idx];
		if(info->seq > *seq){ snap = *info; found = 1; break; }
	}
	printk_restore_irq(iflags);
	if(!found)return -EAGAIN;
	int n = kmsg_format_one(&snap, buf, buflen, 1);
	*seq = snap.seq;
	return (int64_t)n;
}

//日志缓冲区容量
int64_t printk_klog_size(void){
	return PRINTK_TEXT_BUFFER_SIZE;
}

//当前日志条目的文本总字节数
int64_t printk_klog_unread_size(void){
	uint64_t iflags = printk_save_irq();
	cli();
	int64_t total = 0;
	for(int i = 0;i < info_count;i ++){
		int idx = (info_head + i) % PRINTK_COUNT_MAX;
		total += (int64_t)PRINTK_log_info[idx].length + 1;
	}
	printk_restore_irq(iflags);
	if(total > PRINTK_TEXT_BUFFER_SIZE)total = PRINTK_TEXT_BUFFER_SIZE;
	return total;
}
//当前最大日志序号
uint64_t printk_kmsg_last_seq(void){
	uint64_t iflags = printk_save_irq();
	cli();
	uint64_t s = g_klog_seq;
	printk_restore_irq(iflags);
	return s;
}

//当前环形缓冲中的日志条数
int printk_klog_count(void){
	uint64_t iflags = printk_save_irq();
	cli();
	int n = info_count;
	printk_restore_irq(iflags);
	return n;
}

//按旧到新导出全部日志
int64_t printk_klog_read_all(char *buf, int64_t buflen){
	if(!buf || buflen <= 0)return -EINVAL;
	uint64_t iflags = printk_save_irq();
	cli();
	int total = info_count;
	printk_restore_irq(iflags);
	int64_t off = 0;
	for(int i = 0;i < total && off < buflen;i ++){
		uint64_t f2 = printk_save_irq();
		cli();
		int idx = (info_head + i) % PRINTK_COUNT_MAX;
		PRINTK_LOG_INFO_t snap = PRINTK_log_info[idx];
		printk_restore_irq(f2);
		int w = kmsg_format_one(&snap, buf + off, buflen - off, 0);
		if(w <= 0)break;
		off += w;
	}
	return off;
}

//清空全部日志
void printk_klog_clear(void){
	uint64_t iflags = printk_save_irq();
	cli();
	text_pos = 0;
	info_head = 0;
	info_count = 0;
	console_read = 0;
	g_klog_seq = 0;
	if(PRINTK_log_info)memset(PRINTK_log_info, 0, sizeof(PRINTK_LOG_INFO_t) * PRINTK_COUNT_MAX);
	printk_restore_irq(iflags);
}

void print_to_console(int count){
	uint64_t iflags = printk_save_irq();
	cli();
	int i, idx, to_print;
	char buf[320];
	PRINTK_LOG_INFO_t *info;
	const char *lvl;
	uint32_t lvl_color;
	if (!PRINTK_text_buffer || !PRINTK_log_info || info_count == 0){printk_restore_irq(iflags);return;}
	//环形缓冲区满时旧条目被覆盖，游标可能失效，兵底复位
	if (console_read > info_count)console_read = 0;
	to_print = info_count - console_read;
	if (to_print <= 0){
		printk_restore_irq(iflags);
		return;
	}
	if (count < to_print)to_print = count;
	idx = (info_head + console_read) % PRINTK_COUNT_MAX;
	for (i = 0; i < to_print; i++) {
		info = &PRINTK_log_info[(idx + i) % PRINTK_COUNT_MAX];
		if (info->start < 0 || info->length < 0 || info->start + info->length >= PRINTK_TEXT_BUFFER_SIZE)continue;//文本已被覆盖的陈旧条目
		if (info->level > PRINTK_LVL_INFO)continue;//DEBUG级只进环形缓冲区，不上屏
		if((info->fac != PRINTK_FAC_KERNEL) && (info->level > USER_PRINTK_LEVEL))continue;//非内核设施的严重级别日志不显示
		//无等级，原样直出，不套任何格式
		if (info->level == PRINTK_LVL_NONE) {
			int show_len = (info->length < 256) ? info->length : 256;
			memcpy(buf, &PRINTK_text_buffer[info->start], (size_t)show_len);
			buf[show_len] = '\0';
			TTY_Print(buf, CurrentConsoleStyle.TextColor);
			continue;
		}
		lvl = (info->level <= PRINTK_LVL_DEBUG) ? level_strings[info->level] : "?";
		if (info->level <= PRINTK_LVL_ERR)lvl_color = COLOR_RED;
		else if (info->level <= PRINTK_LVL_WARNING)lvl_color = COLOR_YELLOW;
		else if (info->level == PRINTK_LVL_INFO)lvl_color = 0xFFAAE696;
		else lvl_color = COLOR_CYAN;
		TTY_PrintChar('[', COLOR_WHITE);
		sprintf(buf, "%02d:%02d:%02d", info->time.hour, info->time.minute, info->time.second);
		TTY_Print(buf, COLOR_WHITE);
		TTY_PrintChar(']', COLOR_WHITE);
		TTY_PrintChar('[', COLOR_WHITE);
		TTY_Print(lvl, lvl_color);
		TTY_PrintChar(']', COLOR_WHITE);
		int show_len = (info->length < 256) ? info->length : 256;
		memcpy(buf, &PRINTK_text_buffer[info->start], (size_t)show_len);
		buf[show_len] = '\0';
		TTY_Print(buf, CurrentConsoleStyle.TextColor);
		TTY_PrintChar('\n', CurrentConsoleStyle.TextColor);
	}
	console_read += to_print;
	printk_restore_irq(iflags);
}

//读控制寄存器,崩溃现场里一起打出来
static inline uint64_t panic_read_cr0(void){ uint64_t v; __asm__ volatile("mov %%cr0,%0" : "=r"(v)); return v; }
static inline uint64_t panic_read_cr2(void){ uint64_t v; __asm__ volatile("mov %%cr2,%0" : "=r"(v)); return v; }
static inline uint64_t panic_read_cr3(void){ uint64_t v; __asm__ volatile("mov %%cr3,%0" : "=r"(v)); return v; }
static inline uint64_t panic_read_cr4(void){ uint64_t v; __asm__ volatile("mov %%cr4,%0" : "=r"(v)); return v; }

static void panic_line(const char* fmt, ...){
	char buf[256];
	__builtin_va_list args;
	__builtin_va_start(args, fmt);
	vsprintf(buf, fmt, args);
	__builtin_va_end(args);
	printk(PRINTK_EMERG"%s", buf);
}

void panic_report(struct exc_frame *f, const char *msg){
	cli();
	panic_line("==:( KERNEL PANIC: %s ):===", msg);
	panic_line("RIP=%p RSP=%p CS =%p RFLAGS=%p SS=%p", (void*)f->rip, (void*)f->rsp,(void*)f->cs, (void*)f->rflags, (void*)f->ss);
	panic_line("RAX=%p RBX=%p RCX=%p RDX=%p", (void*)f->rax, (void*)f->rbx, (void*)f->rcx, (void*)f->rdx);
	panic_line("RSI=%p RDI=%p RBP=%p R8 =%p", (void*)f->rsi, (void*)f->rdi, (void*)f->rbp, (void*)f->r8);
	panic_line("R9 =%p R10=%p R11=%p R12=%p", (void*)f->r9, (void*)f->r10, (void*)f->r11, (void*)f->r12);
	panic_line("R13=%p R14=%p R15=%p", (void*)f->r13, (void*)f->r14, (void*)f->r15);
	panic_line("CR0=%p CR2=%p CR3=%p CR4=%p", (void*)panic_read_cr0(), (void*)panic_read_cr2(),(void*)panic_read_cr3(), (void*)panic_read_cr4());
	if(current_task)panic_line("task: pid=%d name=%s kstack=%p",(int)current_task->pid, current_task->name, current_task->kernel_stack);
	else panic_line("task: none");
	panic_line("The system will terminate, and then you can restart it.");
	print_to_console(PRINTK_COUNT_MAX);//把日志环形缓冲区刷到屏幕上
	TTY_Flush();//把输出缓冲全部刷出去
	cli();
	SYSTEM_STOP();
}

void panic(const char* fmt, ...){
	char buf[256];
	__builtin_va_list args;
	__builtin_va_start(args, fmt);
	vsprintf(buf, fmt, args);
	__builtin_va_end(args);
	panic_enter(buf, (uint64_t)__builtin_return_address(0));
}
