// SPDX-License-Identifier: GPL-2.0-only
/**
 * include/task.h
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 * Reedx多任务管理
 */
#ifndef _TASK_H_
#define _TASK_H_

#include <klib.h>
#include <mm/vmm.h>
#include <fs.h>
#include <vfs.h>
#include <cred.h>

#define TASK_READY      0
#define TASK_RUNNING    1
#define TASK_BLOCKED    2
#define TASK_TERMINATED 3

#define TASK_CMDLINE_MAX 128//exec时保存的命令行长度上限

//线程上下文
typedef struct task_context {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rdi, rsi, rbp, rbx, rdx, rcx, rax;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
} __attribute__((packed)) task_context_t;

typedef struct list_node wait_queue_head_t;//等待队列头

//FPU/SIMD上下文保存区
typedef struct {
    uint8_t raw[512];
} __attribute__((aligned(16))) fpu_area_t;

//初始化等待队列头
static inline void waitq_init(wait_queue_head_t *wq){
    wq->prev = wq;
    wq->next = wq;
}

typedef struct semaphore {
	int count;//信号量计数值(>0有资源,<=0无资源且|count|=等待者数)
	wait_queue_head_t wq;//等待队列
	spinlock_t lock;//保护信号量的自旋锁
} semaphore_t;

#define CG_PATH_MAX 96 //cgroup路径最长长度
#define TASK_GROUP_MAX 256 //一次抽取的线程组任务数上限
typedef struct task_struct {
    task_context_t      context;    //线程上下文
    pid_t               pid;        //进程ID
    pid_t               tgid;       //线程组ID
    int                 state;      //进程状态
    char                name[16];   //进程名
    char                cmdline[TASK_CMDLINE_MAX];//命令行
    uint32_t            cmdline_len;//cmdline里的有效字节数
    pid_t               parent;     //父进程PID(0=无父进程)
    int                 exit_code;  //退出码(waitpid读取)
    wait_queue_head_t   child_wq;   //等待子进程退出的队列
    mm_struct*          mm;         //用户任务内存信息
    uint64_t            fs_base;    //FS段基址
    int*                clear_child_tid;//set_tid_address注册的清除指针
    int                 futex_timedout;//futex等待是否因超时被唤醒
    void*               kernel_stack;//内核栈指针
    uint64_t            stack_size; //内核栈大小
    uint64_t            sigmask;    //信号掩码
    void*               sigacts;    //信号动作表
    uint64_t            sigpending; //待投递信号位图
    int                 sig_last_code;//最近信号的si_code
    pid_t               sig_last_pid;//最近信号发送者pid
    int                 sig_last_status;//最近信号附加状态
    pid_t               vfork_parent;//等待本进程exec/退出的父进程pid
    int                 vfork_waiting;//父进程是否正在等待
    int                 sig_exit;   //被信号终止时的信号号
    int                 no_new_privs;//PR_SET_NO_NEW_PRIVS标志
    pid_t               ptracer;    //跟踪本进程的tracer(pid)
    uint32_t            ptrace_opts;//PTRACE_O_* 选项
    int                 ptrace_stopped;//正处于ptrace停止点
    int                 ptrace_reported;//当前停止点是否已上报
    int                 ptrace_stop_sig;//上报给wait的信号
    int                 ptrace_sycall;//每次系统调用入口/出口都停
    int                 ptrace_sig;  //恢复时注入的信号
    int                 ptrace_event;//停止事件类型
    int                 ptrace_insys;//正在执行系统调用
    int                 ptrace_exec_trap;//exec后待补的SIGTRAP停止
    uint64_t            ptrace_nr;   //暂存的调用号
    uint64_t            ptrace_args[6];//暂存的六个参数
    uint64_t            ptrace_rip;  //入口快照:用户RIP
    uint64_t            ptrace_rsp;  //入口快照:用户RSP
    uint64_t            ptrace_rax;  //出口快照:返回值
    int                 job_stopped;//因SIGSTOP类信号而停止
    int                 job_stop_sig;//停止信号号
    int                 job_reported;//停止是否已上报给父进程
    cred_t              cred;       //进程身份
    struct list_node    list;       //就绪链表节点
    struct list_node    wait_node;  //等待队列节点
    uint64_t            wake_up_ticks;//msleep超时tick
    fpu_area_t          fpu;        //FXSAVE区
    struct path fs_cwd;             //当前工作目录
    struct path fs_root;            //根目录
    struct mnt_namespace *fs_mntns; //挂载命名空间
    char                cg_path[CG_PATH_MAX];//所属cgroup路径
    fs_file_t          *files;//文件描述符表(同线程组共享)
    uint64_t            utime_us;//用户态CPU时间(微秒)
    uint64_t            stime_us;//内核态CPU时间(微秒)
    uint64_t            cutime_us;//已回收子进程用户态CPU时间(微秒)
    uint64_t            cstime_us;//已回收子进程内核态CPU时间(微秒)
    uint8_t             acct_mode;//当前CPU计时模式:1用户态,0内核态
} task_struct;

fs_file_t* FdTableAlloc(void);//分配一张空fd表
fs_file_t* FdTableCopy(fs_file_t *src);//复制fd表并增加引用
void FdTableGet(fs_file_t *files);//fd表引用+1
void FdTablePut(fs_file_t *files);//fd表引用-1,归零则关闭全部fd并释放
int FdTableUnshare(void);//当前任务fd表被共享时,复制成独立表

void TaskFpuReset(task_struct *t);//把一份任务的FPU状态复位成"刚上电"的样子
void TaskAcctTime(int user);//把距上次记账的CPU时间记到当前任务
void TaskAcctReset(void);//重置CPU计时起点

#define TASK_STRUCT_PAGES 4 //task_struct占用的页数
#define TASK_KERNEL_STACK_PAGES 4 //用户任务内核栈页数
typedef char task_struct_fits_in_pages[(sizeof(task_struct) <= TASK_STRUCT_PAGES * 4096) ? 1 : -1];//结构体不得超出分配的页数

typedef struct mutex {
    int locked;//0=未锁定,1=已锁定
    task_struct *owner;//持有者(NULL=无持有者,只有持有者能解锁)
    wait_queue_head_t wq;//等待队列
    spinlock_t lock;//保护内部状态
} mutex_t;

typedef struct msg_queue {
	void **buf;//消息指针循环缓冲区
	int capacity;//缓冲区容量
	int head;//读位置
	int tail;//写位置
	semaphore_t slots;//空闲槽位信号量(初始=capacity)
	semaphore_t items;//已填充消息信号量(初始=0)
	mutex_t lock;
} msg_queue_t;

typedef struct condition {
	wait_queue_head_t wq;//等待队列
	spinlock_t lock;
} condition_t;

extern task_struct* current_task;//当前运行的任务
extern task_struct* kernel_task;//内核任务
extern task_struct* idle_task;//空闲任务
extern task_struct* init_task;//首个用户程序任务
extern uint64_t user_kernel_stack_top;//当前用户任务的内核栈顶

void TaskExit(void) __attribute__((noreturn));//退出当前任务（标记终止并调度）
void UserTaskExit(long status) __attribute__((noreturn));//用户任务退出

void timeout_wake_check(void);//检查并唤醒超时任务
#define DEFINE_WAIT_QUEUE(name)  wait_queue_head_t name = {&(name), &(name)}

void TaskInit();//初始化多任务环境
pid_t AllocPid(void);//分配新的PID
void  PidReserve(pid_t pid);//预留一个PID
pid_t PidTakeReserved(void);//取走预留的PID,没有返回0
void user_trampoline(void);//从内核栈iretq回ring3
void TaskListAdd(task_struct* t);//将任务加入任务链表
void TaskListRemove(task_struct* t);//将任务从任务链表中移除
task_struct* TaskFind(pid_t pid);//根据PID查找任务
void TaskForEach(int (*cb)(task_struct *t, void *ctx), void *ctx);//遍历所有任务,cb返回非0时提前结束
void TaskSignalDescendants(task_struct *root, int sig);//给root的所有子孙进程投递信号
/**
 * @brief 查找指定父进程的指定子进程
 * @param parent_pid 父进程PID
 * @param child_pid 子进程PID
 * @return 找到返回任务指针,否则NULL
 */
task_struct* TaskFindChild(pid_t parent_pid, pid_t child_pid);
/**
 * @brief 查找指定父进程的僵尸子进程
 * @param parent_pid 父进程PID
 * @param child_pid 子进程PID(<=0表示任意子进程)
 * @return 找到返回僵尸任务指针,否则NULL
 */
task_struct* TaskFindZombie(pid_t parent_pid, pid_t child_pid);
int TaskHasChild(pid_t parent_pid);//父进程是否还有子任务
task_struct* TaskPickNext(void);//从任务链表中取出下一个就绪任务
task_struct* TaskPeekNext(void);//查看下一个就绪任务
/**
 * @brief 获取所有存在的任务结构体指针
 * @param buf  输出缓冲区，存放 task_struct* 数组
 * @param max  缓冲区最大容量（指针个数）
 * @return 实际收集到的任务数量
 */
int TaskGetAll(task_struct **buf, int max);
/**
 * @brief 睡眠指定毫秒
 * @param ms 睡眠时间（毫秒）
 */
void msleep(uint64_t ms);
void sleep_on(wait_queue_head_t *wq);//将当前任务挂到等待队列并切走
void wake_up(wait_queue_head_t *wq);//唤醒等待队列上的一个任务
void wake_up_all(wait_queue_head_t *wq);//唤醒等待队列上的全部任务
void TaskWake(task_struct* t);//将阻塞任务从等待队列摘下并唤醒
/**
 * @brief 初始化信号量
 * @param sem 信号量结构体指针
 * @param initial_count 初始计数值
 */
void sem_init(semaphore_t *sem, int initial_count);
/**
 * @brief P操作:获取信号量,count<=0时阻塞
 * @param sem 信号量结构体指针
 */
void sem_down(semaphore_t *sem);
/**
 * @brief V操作:释放信号量,唤醒一个等待者
 * @param sem 信号量结构体指针
 */
void sem_up(semaphore_t *sem);
/**
 * @brief 非阻塞尝试获取信号量
 * @param sem 信号量结构体指针
 * @return 成功返回1,失败返回0
 */
_Bool sem_trydown(semaphore_t *sem);
/**
 * @brief 初始化互斥锁
 * @param m 互斥锁结构体指针
 */
void mutex_init(mutex_t *m);
/**
 * @brief 加锁,已被持有时阻塞等待
 * @param m 互斥锁结构体指针
 */
void mutex_lock(mutex_t *m);
/**
 * @brief 解锁(仅持有者可调用),唤醒等待者
 * @param m 互斥锁结构体指针
 */
void mutex_unlock(mutex_t *m);
/**
 * @brief 非阻塞尝试加锁:成功返1,失败返0
 * @param m 互斥锁结构体指针
 * @return 成功返回true,失败返回false
 */
_Bool mutex_trylock(mutex_t *m);
/**
 * @brief 初始化消息队列
 * @param q 消息队列结构体指针
 * @param buf 消息缓冲区指针数组（调用者分配）
 * @param capacity 缓冲区容量
 */
void msgq_init(msg_queue_t *q, void **buf, int capacity);
/**
 * @brief 发送消息(队列满时阻塞)
 * @param q 消息队列结构体指针
 * @param msg 消息指针
 */
void msgq_send(msg_queue_t *q, void *msg);
void *msgq_recv(msg_queue_t *q);//接收消息(队列空时阻塞)
/**
 * @brief 非阻塞发送消息
 * @param q 消息队列结构体指针
 * @param msg 消息指针
 * @return 成功返回true,队列满返回false
 */
_Bool msgq_trysend(msg_queue_t *q, void *msg);
void *msgq_tryrecv(msg_queue_t *q);//非阻塞接收:成功返指针,空返NULL
void cond_init(condition_t *cv);//初始化条件变量
void cond_wait(condition_t *cv, mutex_t *m);//释放m并睡眠,被唤醒后重新获取m
void cond_signal(condition_t *cv);//唤醒一个等待者
void cond_broadcast(condition_t *cv);//唤醒所有等待者

void TaskExit();
void schedule();//调度函数

/**
 * @brief 杀死指定任务
 * @param t 任务结构体指针
 * @author Liu Chunyi
 */
void TaskKill(task_struct* t);

/**
 * @brief 把同线程组的其它任务一并终止
 * @param tgid   线程组号
 * @param except 不杀的任务(通常是自己)
 */
void TaskKillGroup(pid_t tgid, task_struct *except);
/**
 * @brief 创建内核线程
 * @param entry 线程入口函数
 * @param stack_size 栈大小
 * @param name 线程名称
 * @return 成功返回线程结构体指针,失败返回NULL
 * @author Liu Chunyi
 */
task_struct* CreateKernelThread(void (*entry)(void),uint64_t stack_size,const char* name);//创建内核线程
/**
 * @brief 创建进程
 * @param entry 用户入口虚拟地址
 * @param mm    用户地址空间（已 mmap 代码/栈，由任务接管引用）
 * @param name  任务名
 * @return 任务结构体，失败返回 NULL
 */
task_struct* CreateProcess(uintptr_t entry, mm_struct* mm, const char* name);

#endif