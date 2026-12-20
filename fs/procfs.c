// SPDX-License-Identifier: GPL-2.0-only
/**
 * fs/procfs.c
 *
 * Copyright (C) 2026 Liu Chunyi
 *
 * 进程与内核状态的伪文件系统
 */
#include <vfs.h>
#include <fs.h>
#include <task.h>
#include <mm/pmm.h>
#include <irq.h>
#include <drives/timer.h>
#include <syscalls.h>
#include <anon.h>
#include <print.h>
#include <signals.h>
#include <cpu.h>
#include <drives/blkdev.h>

#define PROC_BUF_MAX 3072//单个伪文件内容上限

#define KERNEL_CMDLINE "root=/dev/nvme0n1p2 rw console=ttyS0\n"

//伪文件的种类
enum {
    PROC_K_ROOT = 0,  //根目录
    PROC_K_MEMINFO,   //内存用量
    PROC_K_CPUINFO,   //CPU 信息
    PROC_K_VERSION,   //内核版本
    PROC_K_UPTIME,    //开机时间
    PROC_K_STATSYS,   // /proc/stat系统级统计
    PROC_K_MOUNTS,    //挂载表
    PROC_K_SELF,      //指向自己的符号链接
    PROC_K_PIDDIR,    //进程目录
    PROC_K_STATUS,    //进程状态
    PROC_K_CMDLINE,   //命令行
    PROC_K_STAT,      //进程stat行
    PROC_K_FDDIR,     //进程fd目录
    PROC_K_FDLINK,    //单个fd的符号链接
    PROC_K_ENVIRON,   //进程环境变量块
    PROC_K_COMM,      //进程名
    PROC_K_CGROUP,    //进程所属cgroup
    PROC_K_MOUNTINFO, ///proc/mountinfo
    PROC_K_CMDLINE_ROOT,// /proc/cmdline
    PROC_K_FILESYSTEMS, // /proc/filesystems
    PROC_K_SYSDIR,      // /proc/sys
    PROC_K_SYSKERNELDIR,// /proc/sys/kernel
    PROC_K_SYSCTL,      // /proc/sys/* 下的单个参数文件
    PROC_K_SYSFSDIR,    // /proc/sys/fs
    PROC_K_CGROUPS,     // /proc/cgroups
    PROC_K_ROOTLINK,    // /proc/<pid>/root 符号链接
    PROC_K_LIMITS,      // /proc/<pid>/limits
    PROC_K_OOM_SCORE_ADJ,// /proc/<pid>/oom_score_adj
    PROC_K_OOM_SCORE,   // /proc/<pid>/oom_score
    PROC_K_FDINFODIR,   //进程fdinfo目录
    PROC_K_FDINFO,      //单个fd的fdinfo文件
    PROC_K_RANDOMDIR,   // /proc/sys/kernel/random
    PROC_K_BOOTID,      // /proc/sys/kernel/random/boot_id
};

//每个proc inode的私有信息
typedef struct proc_inode_info {
    uint32_t kind;//本inode的种类(PROC_K_*)
    uint32_t pid; //进程相关文件的pid
    uint32_t fd;  //fd相关文件的描述符
    char     link[256];//符号链接的目标
} proc_inode_info_t;

#define PROC_INFO(ino) ((proc_inode_info_t*)(ino)->i_private)

//inode号
#define PROC_INO_ROOT        1ULL
#define PROC_INO_FIXED(k)    ((uint64_t)(2 + (k)))
#define PROC_INO_PID(p)      ((uint64_t)((uint64_t)(p) * 64 + 1024))
#define PROC_INO_PIDFILE(p,k)((uint64_t)(PROC_INO_PID(p) + 1 + (k)))
#define PROC_INO_FDDIR(p)    ((uint64_t)(PROC_INO_PID(p) + 32))
#define PROC_INO_FDLINK(p,f) ((uint64_t)(0x100000000ULL + (uint64_t)(p) * 1024 + (uint64_t)(f)))
#define PROC_INO_FDINFODIR(p) ((uint64_t)(PROC_INO_PID(p) + 33))
#define PROC_INO_FDINFO(p,f)  ((uint64_t)(0x200000000ULL + (uint64_t)(p) * 1024 + (uint64_t)(f)))
#define PROC_INO_SYSDIR      ((uint64_t)0x300000001ULL)
#define PROC_INO_SYSKERNELDIR ((uint64_t)0x300000002ULL)
#define PROC_INO_SYSFSDIR    ((uint64_t)0x300000003ULL)
#define PROC_INO_SYSCTL(i)   ((uint64_t)(0x300000100ULL + (uint64_t)(i)))
#define PROC_INO_RANDOMDIR  ((uint64_t)0x300000004ULL)
#define PROC_INO_BOOTID     ((uint64_t)0x300000005ULL)

// /proc/sys下的可读写参数
typedef struct proc_sysctl_desc {
    const char *name;//文件名
    uint16_t    mode;//权限
    uint32_t    gen; //内容种类
    uint32_t    dir; //所属目录
} proc_sysctl_desc_t;

//参数所在的目录
#define PSYS_DIR_KERNEL 0
#define PSYS_DIR_FS     1

enum {
    PSYS_OSRELEASE = 0,
    PSYS_CAP_LAST_CAP,
    PSYS_PRINTK_DEVKMSG,
    PSYS_CORE_PATTERN,
    PSYS_OSTYPE,
    PSYS_VERSION,
    PSYS_HOSTNAME,
    PSYS_DOMAINNAME,
    PSYS_CONSOLE_LOGLEVEL,
    PSYS_FILE_MAX,
    PSYS_NR_OPEN,
};

static const proc_sysctl_desc_t g_proc_sysctls[] = {
    {"osrelease",           S_IFREG | 0444, PSYS_OSRELEASE,         PSYS_DIR_KERNEL},
    {"cap_last_cap",        S_IFREG | 0444, PSYS_CAP_LAST_CAP,      PSYS_DIR_KERNEL},
    {"printk_devkmsg",      S_IFREG | 0644, PSYS_PRINTK_DEVKMSG,    PSYS_DIR_KERNEL},
    {"core_pattern",        S_IFREG | 0644, PSYS_CORE_PATTERN,      PSYS_DIR_KERNEL},
    {"ostype",              S_IFREG | 0444, PSYS_OSTYPE,            PSYS_DIR_KERNEL},
    {"version",             S_IFREG | 0444, PSYS_VERSION,           PSYS_DIR_KERNEL},
    {"hostname",            S_IFREG | 0644, PSYS_HOSTNAME,          PSYS_DIR_KERNEL},
    {"domainname",          S_IFREG | 0644, PSYS_DOMAINNAME,        PSYS_DIR_KERNEL},
    {"printk",              S_IFREG | 0644, PSYS_CONSOLE_LOGLEVEL,  PSYS_DIR_KERNEL},
    {"file-max",            S_IFREG | 0644, PSYS_FILE_MAX,          PSYS_DIR_FS},
    {"nr_open",             S_IFREG | 0644, PSYS_NR_OPEN,           PSYS_DIR_FS},
};
#define PROC_NSYSCTL ((int)(sizeof(g_proc_sysctls) / sizeof(g_proc_sysctls[0])))

//根目录下的固定文件
static const struct {
    const char *name;//文件名
    uint32_t kind;//文件种类(PROC_K_*)
} g_proc_files[] = {
    {"meminfo",PROC_K_MEMINFO},//内存用量
    {"cpuinfo",PROC_K_CPUINFO},//CPU信息
    {"version",PROC_K_VERSION},//内核版本
    {"uptime",PROC_K_UPTIME},//开机时间
    {"stat",PROC_K_STATSYS},//系统统计
    {"mounts",PROC_K_MOUNTS},//挂载表
    {"mountinfo",PROC_K_MOUNTINFO},//详细挂载表
    {"cmdline",PROC_K_CMDLINE_ROOT},//内核命令行
    {"filesystems",PROC_K_FILESYSTEMS},//已注册的文件系统
    {"cgroups",PROC_K_CGROUPS},//cgroup控制器列表
};
#define PROC_NFILES ((int)(sizeof(g_proc_files) / sizeof(g_proc_files[0])))

//进程目录下的文件
static const struct {
    const char *name;//文件名
    uint32_t kind;//文件种类(PROC_K_*)
} g_proc_pidfiles[] = {
    {"status",PROC_K_STATUS},//进程状态
    {"cmdline",PROC_K_CMDLINE},//命令行
    {"stat",PROC_K_STAT},//进程stat行
    {"environ",PROC_K_ENVIRON},//环境变量块
    {"comm",PROC_K_COMM},//进程名
    {"cgroup",PROC_K_CGROUP},//cgroup归属
    {"root",PROC_K_ROOTLINK},//根目录符号链接
    {"limits",PROC_K_LIMITS},//资源限制
    {"oom_score_adj",PROC_K_OOM_SCORE_ADJ},//OOM调节值
    {"oom_score",PROC_K_OOM_SCORE},//OOM分数
    {"mountinfo",PROC_K_MOUNTINFO},//挂载表
};
#define PROC_NPIDFILES ((int)(sizeof(g_proc_pidfiles) / sizeof(g_proc_pidfiles[0])))

static struct inode_operations g_proc_dir_iops;//目录类操作
static struct inode_operations g_proc_link_iops;//符号链接类操作
static struct file_operations g_proc_dir_fops;//目录类文件操作
static struct file_operations g_proc_file_fops;//普通文件类文件操作

//字符串解析为PID
static int proc_parse_pid(const char *name, uint32_t len){
    if(!len || len > 10)return -1;
    uint32_t v = 0;
    for(uint32_t i = 0;i < len;i ++){
        if(name[i] < '0' || name[i] > '9')return -1;
        v = v * 10 + (uint32_t)(name[i] - '0');
    }
    if(v == 0)return -1;//0号是内核进程,不显示
    return (int)v;
}

//把名字解析成非负十进制数
static int proc_parse_num(const char *name, uint32_t len){
    if(!len || len > 10)return -1;
    uint32_t v = 0;
    for(uint32_t i = 0;i < len;i ++){
        if(name[i] < '0' || name[i] > '9')return -1;
        v = v * 10 + (uint32_t)(name[i] - '0');
    }
    return (int)v;
}

//按(kind, pid)建或取回inode
static struct inode *proc_iget(struct super_block *sb, uint64_t ino, uint32_t kind, uint32_t pid){
    struct inode *inode = IgetLocked(sb, ino);
    if(!inode)return NULL;
    //设置inode的私有信息
    proc_inode_info_t *ii = PROC_INFO(inode);
    if(!ii)return NULL;
    ii->kind = kind;
    ii->pid  = pid;
    ii->fd   = 0;
    ii->link[0] = 0;
    //设置inode的属性
    inode->i_uid = 0;
    inode->i_gid = 0;
    //进程目录的属主取进程自己
    if(kind == PROC_K_PIDDIR || kind == PROC_K_FDDIR){
        task_struct *t = TaskFind((pid_t)pid);
        if(t){
            inode->i_uid = t->cred.euid;
            inode->i_gid = t->cred.egid;
        }
    }
    inode->i_size = 0;
    inode->i_nlink = 1;
    inode->i_fop = &g_proc_file_fops;
    //根目录或或进程目录，设置为目录
    if(kind == PROC_K_ROOT || kind == PROC_K_PIDDIR || kind == PROC_K_FDDIR || kind == PROC_K_FDINFODIR || kind == PROC_K_SYSDIR || kind == PROC_K_SYSKERNELDIR || kind == PROC_K_SYSFSDIR || kind == PROC_K_RANDOMDIR){
        inode->i_mode = (uint16_t)(S_IFDIR | 0555);
        inode->i_nlink = 2;
        inode->i_op = &g_proc_dir_iops;
        inode->i_fop = &g_proc_dir_fops;
    //符号链接
    }else if(kind == PROC_K_SELF || kind == PROC_K_FDLINK || kind == PROC_K_ROOTLINK){
        inode->i_mode = (uint16_t)(S_IFLNK | 0777);
        inode->i_op = &g_proc_link_iops;
        inode->i_fop = NULL;
    //其他文件
    }else if(kind == PROC_K_SYSCTL){
        uint32_t idx = (uint32_t)(ino - PROC_INO_SYSCTL(0));
        if(idx >= (uint32_t)PROC_NSYSCTL)idx = 0;
        inode->i_mode = g_proc_sysctls[idx].mode;
        inode->i_op = NULL;
    }else if(kind == PROC_K_OOM_SCORE_ADJ){
        inode->i_mode = (uint16_t)(S_IFREG | 0644);
        inode->i_op = NULL;
    }else{
        inode->i_mode = (uint16_t)(S_IFREG | 0444);
        inode->i_op = NULL;
    }
    inode->i_state &= ~I_NEW;
    return inode;
}

//写字符串并保证结尾'\0'
static int proc_put_str(char *out, int cap, int pos, const char *s){
    while(*s && pos < cap - 1)out[pos++] = *s++;
    out[pos] = 0;
    return pos;
}

//特性位表
static const struct {
    uint8_t word;
    uint8_t bit;
    const char *name;
} g_cpu_flag_names[] = {
    //叶1 EDX
    {0,0,"fpu"},{0,1,"vme"},{0,2,"de"},{0,3,"pse"},{0,4,"tsc"},{0,5,"msr"},
    {0,6,"pae"},{0,7,"mce"},{0,8,"cx8"},{0,9,"apic"},{0,11,"sep"},{0,12,"mtrr"},
    {0,13,"pge"},{0,14,"mca"},{0,15,"cmov"},{0,16,"pat"},{0,17,"pse36"},
    {0,18,"psn"},{0,19,"clflush"},{0,21,"ds"},{0,22,"acpi"},{0,23,"mmx"},
    {0,24,"fxsr"},{0,25,"sse"},{0,26,"sse2"},{0,27,"ss"},{0,28,"ht"},{0,29,"tm"},
    {0,30,"ia64"},{0,31,"pbe"},
    //叶1 ECX
    {1,0,"sse3"},{1,1,"pclmulqdq"},{1,2,"dtes64"},{1,3,"monitor"},{1,4,"ds_cpl"},
    {1,5,"vmx"},{1,6,"smx"},{1,7,"est"},{1,8,"tm2"},{1,9,"ssse3"},{1,10,"cnxt-id"},
    {1,11,"sdbg"},{1,12,"fma"},{1,13,"cx16"},{1,14,"xtpr"},{1,15,"pdcm"},
    {1,17,"pcid"},{1,18,"dca"},{1,19,"sse4_1"},{1,20,"sse4_2"},{1,21,"x2apic"},
    {1,22,"movbe"},{1,23,"popcnt"},{1,24,"tsc_deadline_timer"},{1,25,"aes"},
    {1,26,"xsave"},{1,27,"osxsave"},{1,28,"avx"},{1,29,"f16c"},{1,30,"rdrand"},
    {1,31,"hypervisor"},
    //扩展叶0x80000001 EDX/ECX
    {2,11,"syscall"},{2,20,"nx"},{2,29,"lm"},
    {3,0,"lahf_lm"},{3,5,"abm"},{3,6,"sse4a"},{3,20,"svm"},
    //叶7 EBX
    {4,0,"fsgsbase"},{4,3,"bmi1"},{4,5,"avx2"},{4,7,"smep"},{4,8,"bmi2"},
    {4,9,"erms"},{4,10,"invpcid"},{4,11,"rtm"},{4,14,"mpx"},{4,16,"avx512f"},
    {4,17,"avx512dq"},{4,18,"rdseed"},{4,19,"adx"},{4,20,"smap"},{4,23,"clflushopt"},
    {4,28,"sha"},{4,29,"avx512bw"},{4,30,"avx512vl"},
    //叶7 ECX
    {5,2,"umip"},{5,3,"pku"},{5,16,"la57"},
};

//CPU厂商与型号
static int proc_gen_cpuinfo(char *out, int cap){
    const cpuinfo_x86_t *cpu = GetCpuInfo();
    char line[160];
    int pos = 0;
    sprintf(line, "processor\t: 0\n");
    pos = proc_put_str(out, cap, pos, line);
    sprintf(line, "vendor_id\t: %s\n", cpu->x86_vendor_id);
    pos = proc_put_str(out, cap, pos, line);
    sprintf(line, "cpu family\t: %u\n", (unsigned)cpu->x86);
    pos = proc_put_str(out, cap, pos, line);
    sprintf(line, "model\t\t: %u\n", (unsigned)cpu->x86_model);
    pos = proc_put_str(out, cap, pos, line);
    if(cpu->x86_model_id[0]){
        sprintf(line, "model name\t: %s\n", cpu->x86_model_id);
        pos = proc_put_str(out, cap, pos, line);
    }
    sprintf(line, "stepping\t: %u\n", (unsigned)cpu->x86_stepping);
    pos = proc_put_str(out, cap, pos, line);
    if(cpu->x86_cache_size){
        sprintf(line, "cache size\t: %u KB\n", (unsigned)cpu->x86_cache_size);
        pos = proc_put_str(out, cap, pos, line);
    }
    if(cpu->x86_max_cores){
        sprintf(line, "siblings\t: %u\n", (unsigned)cpu->x86_max_cores);
        pos = proc_put_str(out, cap, pos, line);
    }
    sprintf(line, "cpu cores\t: %u\n", (unsigned)(cpu->x86_max_cores ? cpu->x86_max_cores : 1));
    pos = proc_put_str(out, cap, pos, line);
    if(cpu->initial_apicid){
        sprintf(line, "apicid\t\t: %u\n", (unsigned)cpu->initial_apicid);
        pos = proc_put_str(out, cap, pos, line);
    }
    pos = proc_put_str(out, cap, pos, "flags\t\t:");
    for(unsigned i = 0; i < sizeof(g_cpu_flag_names) / sizeof(g_cpu_flag_names[0]); i++){
        uint32_t word = g_cpu_flag_names[i].word;
        uint32_t bit = g_cpu_flag_names[i].bit;
        if(!(cpu->x86_capability[word] & (1U << bit)))continue;
        pos = proc_put_str(out, cap, pos, " ");
        pos = proc_put_str(out, cap, pos, g_cpu_flag_names[i].name);
    }
    pos = proc_put_str(out, cap, pos, "\n");
    if(cpu->x86_phys_bits || cpu->x86_virt_bits){
        sprintf(line, "address sizes\t: %u bits physical, %u bits virtual\n",
                (unsigned)cpu->x86_phys_bits, (unsigned)cpu->x86_virt_bits);
        pos = proc_put_str(out, cap, pos, line);
    }
    return pos;
}

//内存用量
static int proc_gen_meminfo(char *out, int cap){
    uint64_t total = GetMemoryTotalSize() / 1024;
    uint64_t freeb = PmmFreeSize() / 1024;
    return sprintf(out, "MemTotal:       %8lu kB\nMemFree:        %8lu kB\n"
                        "MemAvailable:   %8lu kB\n",
                   (unsigned long)total, (unsigned long)freeb, (unsigned long)freeb);
}

//内核版本
static int proc_gen_version(char *out, int cap){
    return sprintf(out,"%s version %s (%s) %s\n",system_utsname.sysname,system_utsname.release,system_utsname.version,system_utsname.machine);
}

//开机时长
static int proc_gen_uptime(char *out, int cap){
    uint64_t ticks = SYSTEM_TimerTicks;
    uint64_t sec  = ticks / OS_TICK_HZ;
    uint64_t frac = (ticks % OS_TICK_HZ) * 100 / OS_TICK_HZ;
    return sprintf(out, "%lu.%02lu %lu.%02lu\n",(unsigned long)sec,(unsigned long)frac,(unsigned long)sec,(unsigned long)frac);
}

//统计进程数
static int proc_count_task(task_struct *t, void *ctx){
    if(!t || t->pid <= 0)return 0;
    (*(int*)ctx) ++;
    return 0;
}

static int proc_gen_stat_sys(char *out, int cap){
    uint64_t ticks = SYSTEM_TimerTicks;
    uint64_t sec   = ticks / OS_TICK_HZ;
    uint64_t now   = rtc_get_epoch();
    uint64_t btime = (now > sec) ? (now - sec) : now;//开机时刻
    uint64_t cs    = ticks * 100 / OS_TICK_HZ;//时钟滴答转百分之一秒
    int ntask = 0;
    TaskForEach(proc_count_task, &ntask);
    return sprintf(out,
        "cpu  %lu %lu %lu %lu 0 0 0 0 0 0\n"
        "cpu0 %lu %lu %lu %lu 0 0 0 0 0 0\n"
        "intr 0\n"
        "ctxt 0\n"
        "btime %lu\n"
        "processes %d\n"
        "procs_running 1\n"
        "procs_blocked 0\n"
        "softirq 0 0 0 0 0 0 0 0 0 0\n",
        (unsigned long)(cs / 2), (unsigned long)(cs / 2), (unsigned long)(cs / 2), (unsigned long)(cs * 8),
        (unsigned long)(cs / 2), (unsigned long)(cs / 2), (unsigned long)(cs / 2), (unsigned long)(cs * 8),
        (unsigned long)btime, ntask);
}

static const char *proc_mount_source(struct vfsmount *m, char *buf, int cap){
    struct super_block *sb = m ? m->mnt_sb : NULL;
    if(sb && sb->s_bdev && sb->s_bdev->bd_name[0]){
        if(sb->s_bdev->bd_name[0] == '/'){
            int n = 0;
            while(sb->s_bdev->bd_name[n] && n < cap - 1){
                buf[n] = sb->s_bdev->bd_name[n];
                n ++;
            }
            buf[n] = 0;
        }else{
            sprintf(buf, "/dev/%s", sb->s_bdev->bd_name);
        }
        return buf;
    }
    return (sb && sb->s_type_name[0]) ? sb->s_type_name : "none";
}

//对外显示的fstype名
static const char *proc_fs_type(struct vfsmount *m){
    const char *type = (m && m->mnt_sb && m->mnt_sb->s_type_name[0]) ? m->mnt_sb->s_type_name : "unknown";
    if(strcmp(type, "procfs") == 0)return "proc";
    return type;
}

//挂载表
typedef struct proc_mounts_ctx {
    char *buf;
    int   cap;
    int   len;
} proc_mounts_ctx_t;

//遍历挂载点的回调,把每个挂载点写入buf
static void proc_mounts_one(struct vfsmount *m, void *ctx){
    proc_mounts_ctx_t *c = (proc_mounts_ctx_t*)ctx;
    if(!m || (c->len >= (c->cap - 1)))return;
    char path[128];
    struct path p;
    //如果挂载点有父挂载点,就从父挂载点看它的挂载目录,否则就从根目录看它的根目录
    if(m->mnt_parent && m->mnt_mountpoint){
        p.dentry = m->mnt_mountpoint;
        p.mnt = m->mnt_parent;
    }else{
        p.dentry = m->mnt_root;
        p.mnt = NULL;
    }
    if(d_path(&p, path, (int)sizeof(path)) < 0)return;
    char src[128];
    const char *source = proc_mount_source(m, src, (int)sizeof(src));
    const char *type = proc_fs_type(m);
    const char *mopts = (m->mnt_flags & MS_RDONLY) ? "ro" : "rw";
    int n = sprintf(c->buf + c->len, "%s %s %s %s 0 0\n", source, path, type, mopts);
    if(n > 0)c->len += n;
}

//遍历挂载点,把所有挂载点写入buf
static int proc_gen_mounts(char *out, int cap){
    proc_mounts_ctx_t c;
    c.buf = out;
    c.cap = cap;
    c.len = 0;
    VfsMountWalk(proc_mounts_one, &c);
    return c.len;
}

//进程状态
static int proc_gen_status(char *out, int cap, uint32_t pid){
    task_struct *t = TaskFind((pid_t)pid);
    if(!t)return -ESRCH;
    (void)cap;
    char st = (t->state == TASK_RUNNING || t->state == TASK_READY) ? 'R'
            : (t->state == TASK_TERMINATED) ? 'Z' : 'S';
    //统计同线程组任务数
    static task_struct *tlist[1024];
    int nt = TaskGetAll(tlist, 1024), threads = 0;
    for(int i = 0;i < nt;i ++)if(tlist[i]->tgid == t->tgid)threads ++;
    //统计默认忽略/捕获的信号
    uint64_t ign = 0, cgt = 0;
    k_sigaction_t *acts = (k_sigaction_t*)t->sigacts;
    for(int s = 1;s < 64;s ++){
        uint64_t h = SIG_DFL;
        if(s != SIGKILL && s != SIGSTOP && acts)h = acts[s].handler;
        if(h == SIG_IGN)ign |= 1ULL << (s - 1);
        else if(h != SIG_DFL)cgt |= 1ULL << (s - 1);
    }
    return sprintf(out,
        "Name:\t%s\nTgid:\t%d\nPid:\t%d\nPPid:\t%d\nState:\t%c\nThreads:\t%d\n"
        "Uid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\n"
        "SigPnd:\t%016lx\nShdPnd:\t%016lx\nSigBlk:\t%016lx\nSigIgn:\t%016lx\nSigCgt:\t%016lx\n",
        t->name, (int)t->tgid, (int)t->pid, (int)t->parent, st, threads,
        (unsigned)t->cred.uid, (unsigned)t->cred.euid, (unsigned)t->cred.suid, (unsigned)t->cred.uid,
        (unsigned)t->cred.gid, (unsigned)t->cred.egid, (unsigned)t->cred.sgid, (unsigned)t->cred.gid,
        (unsigned long)(t->sigpending >> 1), (unsigned long)(t->sigpending >> 1),
        (unsigned long)(t->sigmask >> 1), (unsigned long)ign, (unsigned long)cgt);
}

//命令行
static int proc_gen_cmdline(char *out, int cap, uint32_t pid){
    task_struct *t = TaskFind((pid_t)pid);
    if(!t)return -ESRCH;
    if(!t->cmdline_len){
        int n = (int)strlen(t->name);
        if(n > cap - 2)n = cap - 2;
        memcpy(out, t->name, (size_t)n);
        out[n] = 0;
        return n + 1;
    }
    uint32_t n = t->cmdline_len;
    if(n > (uint32_t)cap)n = (uint32_t)cap;
    memcpy(out, t->cmdline, n);
    return (int)n;
}

//进程stat行
static int proc_gen_stat(char *out, int cap, uint32_t pid){
    task_struct *t = TaskFind((pid_t)pid);
    if(!t)return -ESRCH;
    char state = (t->state == TASK_RUNNING || t->state == TASK_READY) ? 'R' : (t->state == TASK_TERMINATED) ? 'Z' : 'S';
    unsigned long long flags = t->mm ? 0ULL : (1ULL << 21);//PF_KTHREAD
    int n = sprintf(out,"%d (%s) %c %d %d %d 0 -1 %llu 0 0 0 0 0 0 0 0 20 0 1 0 0 0 0 0",
                    (int)t->pid, t->name, state, (int)t->parent, (int)t->pid, (int)t->pid, flags);
    for(int i = 25;i <= 52 && n < cap - 3;i ++)n += sprintf(out + n, " 0");
    return n;
}

//环境变量块
static int proc_gen_environ(char *out, int cap){
    static const char env[] =
        "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin\0"
        "HOME=/\0"
        "TERM=linux\0";
    int len = (int)sizeof(env) - 1;
    if(len > cap)len = cap;
    memcpy(out, env, (size_t)len);
    return len;
}

//进程名(带换行)
static int proc_gen_comm(char *out, int cap, uint32_t pid){
    task_struct *t = TaskFind((pid_t)pid);
    if(!t)return -ESRCH;
    return sprintf(out, "%s\n", t->name);
}

//cgroup归属
static int proc_gen_cgroup(char *out, int cap, uint32_t pid){
    task_struct *t = TaskFind((pid_t)pid);
    const char *p = (t && t->cg_path[0]) ? t->cg_path : "";
    (void)cap;
    return sprintf(out, "0::/%s\n", p);
}

//格式化一行资源限制
static int proc_lim_line(char *out, const char *name, int resource, const char *units){
    uint64_t cur, max;
    char sbuf[24], hbuf[24];
    RlimitGet(resource, &cur, &max);
    if(cur == RLIM_INFINITY)sprintf(sbuf, "unlimited");
    else sprintf(sbuf, "%llu", (unsigned long long)cur);
    if(max == RLIM_INFINITY)sprintf(hbuf, "unlimited");
    else sprintf(hbuf, "%llu", (unsigned long long)max);
    return sprintf(out, "%-25s %-20s %-20s %s\n", name, sbuf, hbuf, units);
}

//资源限制表
static int proc_gen_limits(char *out, int cap){
    (void)cap;
    int n = 0;
    n += sprintf(out + n, "%-25s %-20s %-20s %s\n", "Limit", "Soft Limit", "Hard Limit", "Units");
    n += proc_lim_line(out + n, "Max cpu time",              RLIMIT_CPU,        "seconds");
    n += proc_lim_line(out + n, "Max file size",             RLIMIT_FSIZE,      "bytes");
    n += proc_lim_line(out + n, "Max data size",             RLIMIT_DATA,       "bytes");
    n += proc_lim_line(out + n, "Max stack size",            RLIMIT_STACK,      "bytes");
    n += proc_lim_line(out + n, "Max core file size",        RLIMIT_CORE,       "bytes");
    n += proc_lim_line(out + n, "Max resident set",          RLIMIT_RSS,        "bytes");
    n += proc_lim_line(out + n, "Max processes",             RLIMIT_NPROC,      "processes");
    n += proc_lim_line(out + n, "Max open files",            RLIMIT_NOFILE,     "files");
    n += proc_lim_line(out + n, "Max locked memory",         RLIMIT_MEMLOCK,    "bytes");
    n += proc_lim_line(out + n, "Max address space",         RLIMIT_AS,         "bytes");
    n += proc_lim_line(out + n, "Max file locks",            RLIMIT_LOCKS,      "locks");
    n += proc_lim_line(out + n, "Max pending signals",       RLIMIT_SIGPENDING, "signals");
    n += proc_lim_line(out + n, "Max msgqueue size",         RLIMIT_MSGQUEUE,   "bytes");
    n += proc_lim_line(out + n, "Max nice priority",         RLIMIT_NICE,       "");
    n += proc_lim_line(out + n, "Max realtime priority",     RLIMIT_RTPRIO,     "");
    n += proc_lim_line(out + n, "Max realtime timeout",      RLIMIT_RTTIME,     "us");
    return n;
}

//详细挂载表
typedef struct proc_mountinfo_ctx {
    char *buf;
    int   cap;
    int   len;
    int   id;
    char  prefix[128];
    uint32_t clone_id;
} proc_mountinfo_ctx_t;

//找本命名空间里把根绑到临时目录的克隆挂载,得到前缀路径
static void ns_root_clone_prefix(char *out, int cap, uint32_t *clone_id){
    out[0] = 0;
    *clone_id = 0;
    uint32_t ns = (current_task && current_task->fs_mntns) ? current_task->fs_mntns->id : 0;
    if(!ns)return;
    const struct path *groot = VfsRoot();
    if(!groot || !groot->dentry)return;
    struct list_node *head = VfsMountList();
    for(struct list_node *it = head->next; it != head; it = it->next){
        struct vfsmount *m = (struct vfsmount*)((char*)it - __builtin_offsetof(struct vfsmount, mnt_list));
        if(m->mnt_ns != ns || !m->mnt_parent || !m->mnt_mountpoint)continue;
        if(m->mnt_root != groot->dentry)continue;
        struct path p;
        p.dentry = m->mnt_mountpoint;
        p.mnt = m->mnt_parent;
        if(d_path(&p, out, cap) >= 0)*clone_id = m->mnt_id;
        return;
    }
}

static void proc_mountinfo_one(struct vfsmount *m, void *ctx){
    proc_mountinfo_ctx_t *c = (proc_mountinfo_ctx_t*)ctx;
    if(!m || (c->len >= (c->cap - 1)))return;
    uint32_t ns = (current_task && current_task->fs_mntns) ? current_task->fs_mntns->id : 0;
    if(m->mnt_ns && m->mnt_ns != ns)return;
    char path[128];
    struct path p;
    if(m->mnt_parent && m->mnt_mountpoint){
        p.dentry = m->mnt_mountpoint;
        p.mnt = m->mnt_parent;
    }else{
        p.dentry = m->mnt_root;
        p.mnt = NULL;
    }
    if(d_path(&p, path, (int)sizeof(path)) < 0)
        return;
    //挂在克隆根下的挂载,路径要带上克隆前缀
    if(c->prefix[0] && m->mnt_id != c->clone_id){
        int pl = (int)strlen(c->prefix);
        int pp = (int)strlen(path);
        _Bool hit = (pp >= pl) && (strncmp(path, c->prefix, (size_t)pl) == 0);
        if(!hit && pl + pp < (int)sizeof(path)){
            char tmp[128];
            memcpy(tmp, path, (size_t)pp + 1);
            memcpy(path, c->prefix, (size_t)pl);
            memcpy(path + pl, tmp, (size_t)pp + 1);
        }
    }
    char src[128];
    const char *source = proc_mount_source(m, src, (int)sizeof(src));
    const char *type = proc_fs_type(m);
    unsigned dev = (m->mnt_sb && m->mnt_sb->s_dev > 0) ? (unsigned)m->mnt_sb->s_dev : 0;
    unsigned parent = m->mnt_parent ? m->mnt_parent->mnt_id : m->mnt_id;
    const char *mopts = (m->mnt_flags & MS_RDONLY) ? "ro" : "rw";
    const char *sopts = (m->mnt_sb && (m->mnt_sb->s_flags & MS_RDONLY)) ? "ro" : "rw";
    int n = sprintf(c->buf + c->len, "%u %u 0:%u / %s %s - %s %s %s\n",(unsigned)m->mnt_id, parent, dev, path, mopts, type, source, sopts);
    if(n > 0)c->len += n;
}

static int proc_gen_mountinfo(char *out, int cap){
    proc_mountinfo_ctx_t c;
    c.buf = out;
    c.cap = cap;
    c.len = 0;
    c.id  = 0;
    ns_root_clone_prefix(c.prefix, (int)sizeof(c.prefix), &c.clone_id);
    VfsMountWalk(proc_mountinfo_one, &c);
    return c.len;
}

//该inode是否是procfs的挂载表
int ProcInodeIsMountinfo(struct inode *inode){
    if(!inode || !inode->i_sb)return 0;
    if(strcmp(inode->i_sb->s_type_name, "procfs") != 0)return 0;
    proc_inode_info_t *ii = PROC_INFO(inode);
    if(!ii)return 0;
    return ii->kind == PROC_K_MOUNTINFO;
}

//消费指定fd上的挂载表变化通知
void ProcMountInfoConsumeFd(int fd){
    if(!current_task || fd < 0 || fd >= MAX_FD)return;
    fs_file_t *ff = &current_task->files[fd];
    if(!ff->used || !ff->f || !ff->inode)return;
    if(ProcInodeIsMountinfo(ff->inode))ff->f->f_version = VfsMountSeq();
}

//内核命令行
static int proc_gen_cmdline_root(char *out, int cap){
    return sprintf(out, KERNEL_CMDLINE);
}

// /proc/<pid>/fdinfo/<fd>内容
static int proc_gen_fdinfo(char *out, int cap, uint32_t pid, uint32_t fd){
    uint32_t mid = 0;
    if(current_task && (int)fd >= 0 && (int)fd < MAX_FD && pid == (uint32_t)current_task->pid &&
       current_task->files[fd].used && current_task->files[fd].mnt)
        mid = current_task->files[fd].mnt->mnt_id;
    int n = sprintf(out, "pos:\t0\nflags:\t02\nmnt_id:\t%u\nino:\t0\n", mid);
    if(n >= cap)return n;
    if(!current_task || (int)fd < 0 || (int)fd >= MAX_FD)return n;
    if(pid != (uint32_t)current_task->pid)return n;
    if(!current_task->files[fd].used || !current_task->files[fd].anon)return n;
    long p = AnonPidFdPid((int)fd);
    if(p > 0)n += sprintf(out + n, "Pid:\t%d\nNSpid:\t%d\n", (int)p, (int)p);
    return n;
}

//cgroup控制器列表
static int proc_gen_cgroups(char *out, int cap){
    return sprintf(out,
        "#subsys_name\thierarchy\tnum_cgroups\tenabled\n"
        "cpuset\t0\t1\t1\n"
        "cpu\t0\t1\t1\n"
        "memory\t0\t1\t1\n"
        "pids\t0\t1\t1\n");
}

//已注册的文件系统列表
static int proc_gen_filesystems(char *out, int cap){
    return sprintf(out,
        "nodev\tsysfs\n"
        "nodev\tproc\n"
        "nodev\ttmpfs\n"
        "nodev\tdevtmpfs\n"
        "nodev\tcgroup2\n"
        "\text2\n"
        "\text4\n"
        "\tvfat\n");
}

// /proc/sys/kernel/* 内容
static int proc_gen_sysctl(char *out, int cap, uint32_t idx){
    if(idx >= (uint32_t)PROC_NSYSCTL)return -EINVAL;
    switch(g_proc_sysctls[idx].gen){
        case PSYS_OSRELEASE:        return sprintf(out, "%s\n", system_utsname.release);
        case PSYS_OSTYPE:           return sprintf(out, "%s\n", system_utsname.sysname);
        case PSYS_VERSION:          return sprintf(out, "%s\n", system_utsname.version);
        case PSYS_CAP_LAST_CAP:     return sprintf(out, "40\n");
        case PSYS_PRINTK_DEVKMSG:   return sprintf(out, "ratelimit\n");
        case PSYS_CORE_PATTERN:     return sprintf(out, "core\n");
        case PSYS_HOSTNAME:         return sprintf(out, "%s\n", system_utsname.nodename);
        case PSYS_DOMAINNAME:       return sprintf(out, "localdomain\n");
        case PSYS_CONSOLE_LOGLEVEL: return sprintf(out, "7\t4\t1\t7\n");
        case PSYS_FILE_MAX:         return sprintf(out, "1048576\n");
        case PSYS_NR_OPEN:          return sprintf(out, "1048576\n");
        default:                    return -EINVAL;
    }
}

static void proc_boot_id_str(char *out){
    static uint64_t g_boot[2] = {0, 0};
    if(!g_boot[0] && !g_boot[1]){
        uint64_t a = rtc_get_epoch();
        uint64_t b = (uint64_t)SYSTEM_TimerTicks;
        uint64_t x = a * 6364136223846793005ULL + b;
        uint64_t y = b * 1442695040888963407ULL + a;
        g_boot[0] = x ^ (x >> 33) ^ 0x9e3779b97f4a7c15ULL;
        g_boot[1] = y ^ (y << 31) ^ 0xbf58476d1ce4e5b9ULL;
        if(!g_boot[0] && !g_boot[1])g_boot[0] = 1;
    }
    sprintf(out, "%08x-%04x-%04x-%04x-%012llx\n",
            (unsigned)(g_boot[0] >> 32),
            (unsigned)((g_boot[0] >> 16) & 0xFFFFu),
            (unsigned)(g_boot[0] & 0xFFFFu),
            (unsigned)((g_boot[1] >> 48) & 0xFFFFu),
            (unsigned long long)(g_boot[1] & 0xFFFFFFFFFFFFULL));
}

//按种类生成内容
static int proc_gen(char *out, int cap, const proc_inode_info_t *ii){
    switch(ii->kind){
        case PROC_K_BOOTID: proc_boot_id_str(out); return (int)strlen(out);
        case PROC_K_MEMINFO: return proc_gen_meminfo(out, cap);
        case PROC_K_CPUINFO: return proc_gen_cpuinfo(out, cap);
        case PROC_K_VERSION: return proc_gen_version(out, cap);
        case PROC_K_UPTIME:  return proc_gen_uptime(out, cap);
        case PROC_K_STATSYS: return proc_gen_stat_sys(out, cap);
        case PROC_K_MOUNTS:  return proc_gen_mounts(out, cap);
        case PROC_K_MOUNTINFO: return proc_gen_mountinfo(out, cap);
        case PROC_K_CMDLINE_ROOT: return proc_gen_cmdline_root(out, cap);
        case PROC_K_FILESYSTEMS:  return proc_gen_filesystems(out, cap);
        case PROC_K_CGROUPS:      return proc_gen_cgroups(out, cap);
        case PROC_K_SYSCTL:       return proc_gen_sysctl(out, cap, ii->fd);
        case PROC_K_STATUS:  return proc_gen_status(out, cap, ii->pid);
        case PROC_K_CMDLINE: return proc_gen_cmdline(out, cap, ii->pid);
        case PROC_K_STAT:    return proc_gen_stat(out, cap, ii->pid);
        case PROC_K_ENVIRON: return proc_gen_environ(out, cap);
        case PROC_K_COMM:    return proc_gen_comm(out, cap, ii->pid);
        case PROC_K_CGROUP:  return proc_gen_cgroup(out, cap, ii->pid);
        case PROC_K_LIMITS:  return proc_gen_limits(out, cap);
        case PROC_K_OOM_SCORE_ADJ: return sprintf(out, "0\n");
        case PROC_K_OOM_SCORE:     return sprintf(out, "0\n");
        case PROC_K_FDINFO:        return proc_gen_fdinfo(out, cap, ii->pid, ii->fd);
        default:             return -EINVAL;
    }
}

//读
static int64_t proc_read(struct file *f, char *buf, uint64_t len, uint64_t *pos){
    if(!f || !f->f_inode || !buf || !pos)return -EINVAL;
    proc_inode_info_t *ii = PROC_INFO(f->f_inode);
    if(!ii)return -EINVAL;
    //生成内容到临时缓冲区
    char tmp[PROC_BUF_MAX];
    int n = proc_gen(tmp, (int)sizeof(tmp), ii);
    if(n < 0)return n;
    if(ii->kind == PROC_K_MOUNTINFO && *pos == 0)f->f_version = VfsMountSeq();//挂载表读完一遭后消费掉挂载变化通知
    //从临时缓冲区拷贝到用户缓冲区
    uint64_t off = *pos;
    if(off >= (uint64_t)n)return 0;
    uint64_t k = (uint64_t)n - off;
    if(k > len)k = len;
    memcpy(buf, tmp + off, (size_t)k);
    *pos = off + k;
    return (int64_t)k;
}

//符号链接的目标
static int proc_get_link(struct dentry *dentry, struct inode *inode, const char **target){
    (void)dentry;
    proc_inode_info_t *ii = inode ? PROC_INFO(inode) : NULL;
    if(!ii || !target)return -EINVAL;
    ii->link[0] = 0;
    if(ii->kind == PROC_K_SELF){
        int pid = current_task ? (int)current_task->pid : 0;
        sprintf(ii->link, "%d", pid);
        *target = ii->link;
        return 0;
    }
    if(ii->kind == PROC_K_ROOTLINK){
        ii->link[0] = '/';
        ii->link[1] = 0;
        *target = ii->link;
        return 0;
    }
    if(ii->kind == PROC_K_FDLINK){
        task_struct *t = TaskFind((pid_t)ii->pid);
        if(!t)return -ESRCH;
        if(!t->files || ii->fd >= (uint32_t)MAX_FD || !t->files[ii->fd].used)return -ENOENT;
        fs_file_t *ff = &t->files[ii->fd];
        if(ff->dentry){
            struct path p;
            p.dentry = ff->dentry;
            p.mnt    = ff->mnt;
            if(d_path(&p, ii->link, (int)sizeof(ii->link)) < 0)ii->link[0] = 0;
        }
        if(!ii->link[0])sprintf(ii->link, "anon_inode:[%d]", (int)ii->fd);
        *target = ii->link;
        return 0;
    }
    return -EINVAL;
}

//按名字造一个inode并挂到dentry上
static struct dentry *proc_add(struct inode *dir,struct dentry *dentry,uint64_t ino,uint32_t kind,uint32_t pid,uint32_t fd){
    struct inode *inode = proc_iget(dir->i_sb, ino, kind, pid);
    if(!inode){
        d_add(dentry, NULL);
        return NULL;
    }
    proc_inode_info_t *ii = PROC_INFO(inode);
    if(ii)ii->fd = fd;
    d_add(dentry, inode);
    Iput(inode);
    return dentry;
}

//按名字查找子文件或子目录
static struct dentry *proc_lookup(struct inode *dir, struct dentry *dentry, unsigned flags){
    (void)flags;
    proc_inode_info_t *di = PROC_INFO(dir);
    if(!di){
        d_add(dentry, NULL);
        return NULL;
    }
    const char *name = dentry->d_name;
    uint32_t len = dentry->d_name_len;
    //根目录下的文件或目录
    if(di->kind == PROC_K_ROOT){
        if(len == 4 && memcmp(name, "self", 4) == 0)return proc_add(dir, dentry, PROC_INO_FIXED(PROC_NFILES), PROC_K_SELF, 0, 0);
        if(len == 3 && memcmp(name, "sys", 3) == 0)return proc_add(dir, dentry, PROC_INO_SYSDIR, PROC_K_SYSDIR, 0, 0);
        //固定文件
        for(int i = 0;i < PROC_NFILES;i ++){
            if((strlen(g_proc_files[i].name) == len) && (memcmp(g_proc_files[i].name, name, len) == 0))return proc_add(dir, dentry, PROC_INO_FIXED(i), g_proc_files[i].kind, 0, 0);
        }
        //进程目录
        int pid = proc_parse_pid(name, len);
        if(pid > 0 && TaskFind((pid_t)pid))return proc_add(dir, dentry, PROC_INO_PID(pid), PROC_K_PIDDIR, (uint32_t)pid, 0);
    //进程目录下的文件
    }else if(di->kind == PROC_K_PIDDIR){
        for(int i = 0;i < PROC_NPIDFILES;i ++){
            if((strlen(g_proc_pidfiles[i].name) == len) && (memcmp(g_proc_pidfiles[i].name, name, len) == 0)){
                if(!TaskFind((pid_t)di->pid))break;
                return (proc_add(dir, dentry, PROC_INO_PIDFILE(di->pid, i + 1),g_proc_pidfiles[i].kind, di->pid, 0));
            }
        }
        if(len == 2 && memcmp(name, "fd", 2) == 0 && TaskFind((pid_t)di->pid))return proc_add(dir, dentry, PROC_INO_FDDIR(di->pid), PROC_K_FDDIR, di->pid, 0);//fd目录
        if(len == 6 && memcmp(name, "fdinfo", 6) == 0 && TaskFind((pid_t)di->pid))return proc_add(dir, dentry, PROC_INO_FDINFODIR(di->pid), PROC_K_FDINFODIR, di->pid, 0);//fdinfo目录
    }else if(di->kind == PROC_K_SYSDIR){
        if(len == 6 && memcmp(name, "kernel", 6) == 0)return proc_add(dir, dentry, PROC_INO_SYSKERNELDIR, PROC_K_SYSKERNELDIR, 0, 0);
        if(len == 2 && memcmp(name, "fs", 2) == 0)return proc_add(dir, dentry, PROC_INO_SYSFSDIR, PROC_K_SYSFSDIR, 0, 0);
    }else if(di->kind == PROC_K_SYSKERNELDIR || di->kind == PROC_K_SYSFSDIR){
        if(di->kind == PROC_K_SYSKERNELDIR && len == 6 && memcmp(name, "random", 6) == 0)
            return proc_add(dir, dentry, PROC_INO_RANDOMDIR, PROC_K_RANDOMDIR, 0, 0);
        uint32_t want = (di->kind == PROC_K_SYSFSDIR) ? PSYS_DIR_FS : PSYS_DIR_KERNEL;
        for(int i = 0;i < PROC_NSYSCTL;i ++){
            if(g_proc_sysctls[i].dir != want)continue;
            if((strlen(g_proc_sysctls[i].name) == len) && (memcmp(g_proc_sysctls[i].name, name, len) == 0))
                return proc_add(dir, dentry, PROC_INO_SYSCTL(i), PROC_K_SYSCTL, 0, (uint32_t)i);
        }
    }else if(di->kind == PROC_K_RANDOMDIR){
        if(len == 7 && memcmp(name, "boot_id", 7) == 0)
            return proc_add(dir, dentry, PROC_INO_BOOTID, PROC_K_BOOTID, 0, 0);
    //fd目录下的描述符
    }else if(di->kind == PROC_K_FDDIR){
        task_struct *t = TaskFind((pid_t)di->pid);
        int fd = proc_parse_num(name, len);
        if(t && t->files && fd >= 0 && fd < MAX_FD && t->files[fd].used)return proc_add(dir, dentry, PROC_INO_FDLINK(di->pid, fd), PROC_K_FDLINK, di->pid, (uint32_t)fd);
    //fdinfo目录下的描述符信息文件
    }else if(di->kind == PROC_K_FDINFODIR){
        task_struct *t = TaskFind((pid_t)di->pid);
        int fd = proc_parse_num(name, len);
        if(t && t->files && fd >= 0 && fd < MAX_FD && t->files[fd].used)return proc_add(dir, dentry, PROC_INO_FDINFO(di->pid, fd), PROC_K_FDINFO, di->pid, (uint32_t)fd);
    }
    d_add(dentry, NULL);//负缓存
    return NULL;
}

//列进程目录时把pid报上去
static int proc_emit_pid(task_struct *t, void *ctx){
    void **args = (void**)ctx;
    int (*emit)(void*, const char*, int, uint64_t, int, int64_t) = args[0];
    void *c = args[1];
    int64_t *off = (int64_t*)args[2];
    if(!t || t->pid <= 0)return 0;
    char name[12];
    int n = sprintf(name, "%d", (int)t->pid);
    emit(c, name, n, PROC_INO_PID(t->pid), S_IFDIR, (*off) ++);
    return 0;
}

//遍历目录
static int proc_iterate(struct file *f,void *ctx,int (*emit)(void *ctx,const char *name,int namelen,uint64_t ino,int type,int64_t next_off)){
    if(!f || !f->f_inode || !emit)return -EINVAL;
    proc_inode_info_t *ii = PROC_INFO(f->f_inode);
    if(!ii)return -EINVAL;
    int64_t off = 0;
    if(ii->kind == PROC_K_ROOT){
        emit(ctx, "self", 4, PROC_INO_FIXED(PROC_NFILES), S_IFLNK, off ++);
        for(int i = 0;i < PROC_NFILES;i ++)emit(ctx, g_proc_files[i].name, (int)strlen(g_proc_files[i].name),PROC_INO_FIXED(i), S_IFREG, off ++);
        void *args[3];
        args[0] = (void*)emit;
        args[1] = ctx;
        args[2] = &off;
        TaskForEach(proc_emit_pid, args);
    }else if(ii->kind == PROC_K_PIDDIR){
        for(int i = 0;i < PROC_NPIDFILES;i ++)emit(ctx, g_proc_pidfiles[i].name,(int)strlen(g_proc_pidfiles[i].name),PROC_INO_PIDFILE(ii->pid, i + 1), S_IFREG, off ++);
        emit(ctx, "fd", 2, PROC_INO_FDDIR(ii->pid), S_IFDIR, off ++);
        emit(ctx, "fdinfo", 6, PROC_INO_FDINFODIR(ii->pid), S_IFDIR, off ++);
    }else if(ii->kind == PROC_K_SYSDIR){
        emit(ctx, "kernel", 6, PROC_INO_SYSKERNELDIR, (int)S_IFDIR, 0);
        emit(ctx, "fs", 2, PROC_INO_SYSFSDIR, (int)S_IFDIR, 1);
    }else if(ii->kind == PROC_K_SYSKERNELDIR || ii->kind == PROC_K_SYSFSDIR){
        if(ii->kind == PROC_K_SYSKERNELDIR)emit(ctx, "random", 6, PROC_INO_RANDOMDIR, (int)S_IFDIR, 0);
        uint32_t want = (ii->kind == PROC_K_SYSFSDIR) ? PSYS_DIR_FS : PSYS_DIR_KERNEL;
        for(int i = 0;i < PROC_NSYSCTL;i ++){
            if(g_proc_sysctls[i].dir != want)continue;
            emit(ctx, g_proc_sysctls[i].name, (int)strlen(g_proc_sysctls[i].name),PROC_INO_SYSCTL(i), (int)S_IFREG, off ++);
        }
    }else if(ii->kind == PROC_K_RANDOMDIR){
        emit(ctx, "boot_id", 7, PROC_INO_BOOTID, (int)S_IFREG, 0);
    }else if(ii->kind == PROC_K_FDDIR){
        task_struct *t = TaskFind((pid_t)ii->pid);
        if(t && t->files){
            for(int fd = 0;fd < MAX_FD;fd ++){
                if(!t->files[fd].used)continue;
                char name[12];
                int n = sprintf(name, "%d", fd);
                emit(ctx, name, n, PROC_INO_FDLINK(ii->pid, fd), S_IFLNK, off ++);
            }
        }
    }else if(ii->kind == PROC_K_FDINFODIR){
        task_struct *t = TaskFind((pid_t)ii->pid);
        if(t && t->files){
            for(int fd = 0;fd < MAX_FD;fd ++){
                if(!t->files[fd].used)continue;
                char name[12];
                int n = sprintf(name, "%d", fd);
                emit(ctx, name, n, PROC_INO_FDINFO(ii->pid, fd), S_IFREG, off ++);
            }
        }
    }
    return 0;
}

static struct inode_operations g_proc_dir_iops = {
    .lookup = proc_lookup,
};

static struct inode_operations g_proc_link_iops = {
    .get_link = proc_get_link,
};

static struct file_operations g_proc_dir_fops = {
    .iterate = proc_iterate,
};

static int64_t proc_write(struct file *f, const char *buf, uint64_t len, uint64_t *pos){
    if(!f || !f->f_inode)return -EINVAL;
    proc_inode_info_t *ii = PROC_INFO(f->f_inode);
    if(!ii)return -EINVAL;
    if(ii->kind == PROC_K_SYSCTL){
        if((g_proc_sysctls[ii->fd].mode & 0222) == 0)return -EPERM;
    }else if(ii->kind == PROC_K_OOM_SCORE_ADJ){
    }else if(ii->kind != PROC_K_CMDLINE_ROOT && ii->kind != PROC_K_FILESYSTEMS){
        return -EPERM;
    }
    if(pos)*pos += len;
    return (int64_t)len;
}

static struct file_operations g_proc_file_fops = {
    .read  = proc_read,
    .write = proc_write,
};

uint32_t ProcFsInodeSize(void){
    return (uint32_t)(sizeof(struct inode) + sizeof(proc_inode_info_t));
}

const struct super_operations *ProcFsSuperOps(void){
    return NULL;
}

//建立procfs的超级块与根目录
struct dentry *ProcFsFillSuper(struct super_block *sb){
    if(!sb)return NULL;
    struct inode *root = proc_iget(sb, PROC_INO_ROOT, PROC_K_ROOT, 0);
    if(!root)return NULL;
    struct dentry *d = d_alloc(NULL, "/");
    if(!d)return NULL;
    d_add(d, root);
    Iput(root);
    sb->s_root = d;
    sb->s_root_inode = root;
    return d;
}
