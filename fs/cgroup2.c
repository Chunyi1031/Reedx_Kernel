// SPDX-License-Identifier: GPL-2.0-only
/**
 * fs/cgroup2.c
 *
 * Copyright (C) 2026 Liu Chunyi
 *
 * cgroup v2 统一层次的最小实现
 *
 * 由DeepSeek V4.1 Flash生成
 */
#include <vfs.h>
#include <task.h>
#include <signals.h>
#include <inotify.h>
#include <mm/kslab.h>
#include <print.h>

//节点种类
enum {
    CG2_K_DIR = 0,  //目录(根目录也是目录)
    CG2_K_FILE,     //伪文件
};

//伪文件编号
enum {
    CG2_F_CONTROLLERS = 0,//可用控制器
    CG2_F_SUBTREE,        //子树启用的控制器
    CG2_F_PROCS,          //进程列表
    CG2_F_THREADS,        //线程列表
    CG2_F_EVENTS,         //populated/frozen
    CG2_F_TYPE,           //domain/threaded
    CG2_F_STAT,           //层级统计
    CG2_F_MAXDEPTH,       //最大深度
    CG2_F_MAXDESC,        //最大后代数
    CG2_F_FREEZE,         //冻结开关
    CG2_F_KILL,           //杀光成员
    CG2_F_PRESSURE,       //PSI(占位)
    CG2_F_PIDS_CURRENT,   //当前进程数
    CG2_F_PIDS_MAX,       //进程数上限
    CG2_F_CPUSET_CPUS,    //允许的CPU
    CG2_F_CPUSET_MEMS,    //允许的内存节点
    CG2_F_CPUSET_CPUS_EF, //生效的CPU
    CG2_F_CPUSET_MEMS_EF, //生效的内存节点
};

//每个cgroup目录/伪文件都有的伪文件表
static const struct {
    const char *name;   //文件名
    uint16_t    mode;   //权限
    _Bool       writable;//是否允许写
} g_cg2_files[] = {
    {"cgroup.controllers",      S_IFREG | 0444, false},
    {"cgroup.subtree_control",  S_IFREG | 0644, true },
    {"cgroup.procs",            S_IFREG | 0644, true },
    {"cgroup.threads",          S_IFREG | 0644, true },
    {"cgroup.events",           S_IFREG | 0444, false},
    {"cgroup.type",             S_IFREG | 0444, false},
    {"cgroup.stat",             S_IFREG | 0444, false},
    {"cgroup.max.depth",        S_IFREG | 0644, true },
    {"cgroup.max.descendants",  S_IFREG | 0644, true },
    {"cgroup.freeze",           S_IFREG | 0644, true },
    {"cgroup.kill",             S_IFREG | 0200, true },
    {"cgroup.pressure",         S_IFREG | 0444, false},
    {"pids.current",            S_IFREG | 0444, false},
    {"pids.max",                S_IFREG | 0644, true },
    {"cpuset.cpus",             S_IFREG | 0644, true },
    {"cpuset.mems",             S_IFREG | 0644, true },
    {"cpuset.cpus.effective",   S_IFREG | 0444, false},
    {"cpuset.mems.effective",   S_IFREG | 0444, false},
};
#define CG2_NFILES ((int)(sizeof(g_cg2_files) / sizeof(g_cg2_files[0])))

typedef struct cg2_inode_info {
    uint32_t         kind;    //CG2_K_*
    uint32_t         fid;     //伪文件编号(CG2_K_FILE时有效)
    char             path[CG_PATH_MAX];//本cgroup路径
    struct list_node children;//子目录dentry链(挂在d_alias上)
} cg2_inode_info_t;

static const struct inode_operations g_cg2_dir_iops;//目录操作表
static const struct file_operations  g_cg2_dir_fops;//目录遍历操作表
static const struct file_operations  g_cg2_file_fops;//伪文件读写操作表

#define CG2_INFO(inode) ((cg2_inode_info_t*)(inode)->i_private)

//伪文件的inode号:(所在目录ino << 16) | 0x8000 | 文件编号
#define CG2_INO_FILE(dino, fid) ((uint64_t)(((uint64_t)(dino) << 16) | 0x8000ULL | (uint64_t)(fid)))
#define CG2_INO_IS_FILE(ino)    (((ino) & 0x8000ULL) != 0)

static inline void l_add_tail(struct list_node *n, struct list_node *head){
    n->prev = head->prev;
    n->next = head;
    head->prev->next = n;
    head->prev = n;
}

static inline void l_del(struct list_node *n){
    n->prev->next = n->next;
    n->next->prev = n->prev;
    n->prev = n->next = NULL;
}

//目录的children链用的是 dentry->d_fsnode 节点
#define alias_dentry(node) ((struct dentry*)((uintptr_t)(node) - __builtin_offsetof(struct dentry, d_fsnode)))

#define CG2_TASK_BATCH 1024 //一次抽取的任务数上限

typedef int (*dir_emit_t)(void *ctx, const char *name, int namelen,
                          uint64_t ino, int type, int64_t next_off);

//==================== 内容生成 ====================
//任务所在cgroup是否在本cgroup(含子树)里
static int cg2_path_match(const char *cg, const char *path){
    int pl = (int)strlen(path);
    if(pl == 0)return 1;
    for(int i = 0;i < pl;i ++)if(cg[i] != path[i])return 0;
    return cg[pl] == 0 || cg[pl] == '/';
}

//把任务登记到指定cgroup
static void cg2_set_task_path(task_struct *t, const char *path){
    if(!t)return;
    int l = (int)strlen(path);
    if(l >= CG_PATH_MAX)l = CG_PATH_MAX - 1;
    memcpy(t->cg_path, path, (size_t)l);
    t->cg_path[l] = 0;
}

//通知指定cgroup路径及其各级祖先的cgroup.events发生变化
void Cg2NotifyEvents(const char *cgpath){
    if(!cgpath || !cgpath[0])return;
    char rel[CG_PATH_MAX];
    const char *p = cgpath;
    while(*p == '/')p ++;
    int off = 0;
    while(*p && off < CG_PATH_MAX - 2){
        const char *e = p;
        while(*e && *e != '/')e ++;
        int len = (int)(e - p);
        if(off + len >= CG_PATH_MAX - 1)break;
        memcpy(rel + off, p, (size_t)len);
        off += len;
        rel[off] = 0;
        InotifyNotifyCgroupEvents(rel);
        if(*e != '/')break;
        rel[off ++] = '/';
        p = e + 1;
    }
}

//任务是否算本cgroup的活成员
static _Bool cg2_is_member(task_struct *t, const char *path){
    if(!t || !t->mm)return 0;
    if(t->state == TASK_TERMINATED)return 0;
    return (_Bool)cg2_path_match(t->cg_path, path);
}

//本cgroup(含子树)里的任务数
static int cg2_count_pids(const char *path){
    static task_struct *victims[CG2_TASK_BATCH];
    int n = TaskGetAll(victims, CG2_TASK_BATCH), c = 0;
    for(int i = 0;i < n;i ++)if(cg2_is_member(victims[i], path))c ++;
    return c;
}

//列出本cgroup里的pid
static int cg2_list_pids(char *out, int cap, const char *path, _Bool leaders_only){
    static task_struct *victims[CG2_TASK_BATCH];
    int n = TaskGetAll(victims, CG2_TASK_BATCH), off = 0;
    for(int i = 0;i < n;i ++){
        int k;
        if(!cg2_is_member(victims[i], path))continue;
        if(leaders_only && victims[i]->tgid != victims[i]->pid)continue;
        if(off + 8 >= cap)break;
        k = sprintf(out + off, "%d\n", (int)victims[i]->pid);
        if(k <= 0)break;
        off += k;
    }
    return off;
}

//杀掉本cgroup(含子树)里的全部任务
static void cg2_kill_all(const char *path){
    static task_struct *victims[CG2_TASK_BATCH];
    int n = TaskGetAll(victims, CG2_TASK_BATCH);
    pid_t sender = current_task ? current_task->pid : 0;
    for(int i = 0;i < n;i ++){
        if(!cg2_is_member(victims[i], path))continue;
        if(victims[i]->pid <= 1)continue;
        SignalSend(victims[i], SIGKILL, SI_USER, sender, 0);
    }
}

static int cg2_gen(char *out, int cap, cg2_inode_info_t *ci){
    uint32_t fid = ci ? ci->fid : 0;
    const char *cgp = ci ? ci->path : "";
    switch(fid){
        case CG2_F_CONTROLLERS:
            return sprintf(out, "cpuset pids\n");
        case CG2_F_SUBTREE:
            return 0;//初始没有启用任何控制器
        case CG2_F_PROCS:
            return cg2_list_pids(out, cap, cgp, true);
        case CG2_F_THREADS:
            return cg2_list_pids(out, cap, cgp, false);
        case CG2_F_EVENTS:
            return sprintf(out, "populated %d\nfrozen 0\n", cg2_count_pids(cgp) ? 1 : 0);
        case CG2_F_TYPE:
            return sprintf(out, "domain\n");
        case CG2_F_STAT:
            return sprintf(out, "nr_descendants 0\nnr_dying_descendants 0\n");
        case CG2_F_MAXDEPTH:
        case CG2_F_MAXDESC:
            return sprintf(out, "max\n");
        case CG2_F_FREEZE:
            return sprintf(out, "0\n");
        case CG2_F_KILL:
            return 0;//只写
        case CG2_F_PRESSURE:
            return sprintf(out, "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
        case CG2_F_PIDS_CURRENT:
            return sprintf(out, "%d\n", cg2_count_pids(cgp));
        case CG2_F_PIDS_MAX:
            return sprintf(out, "max\n");
        case CG2_F_CPUSET_CPUS:
        case CG2_F_CPUSET_MEMS:
        case CG2_F_CPUSET_CPUS_EF:
        case CG2_F_CPUSET_MEMS_EF:
            return sprintf(out, "0\n");
        default:
            return -EINVAL;
    }
    (void)cap;
}

//==================== inode ====================
static struct inode *cg2_iget_dir(struct super_block *sb, uint64_t ino){
    struct inode *inode = IgetLocked(sb, ino);
    if(!inode)return NULL;
    cg2_inode_info_t *ci = CG2_INFO(inode);
    if(!ci)return NULL;
    ci->kind = CG2_K_DIR;
    ci->fid  = 0;
    ci->path[0] = 0;
    ci->children.prev = &ci->children;
    ci->children.next = &ci->children;
    inode->i_mode  = (uint16_t)(S_IFDIR | 0755);
    inode->i_uid   = 0;
    inode->i_gid   = 0;
    inode->i_size  = 0;
    inode->i_nlink = 2;
    inode->i_op    = &g_cg2_dir_iops;
    inode->i_fop   = &g_cg2_dir_fops;
    inode->i_state &= ~I_NEW;
    return inode;
}

static struct inode *cg2_iget_file(struct super_block *sb, uint64_t ino, uint32_t fid, const char *cgpath){
    struct inode *inode = IgetLocked(sb, ino);
    if(!inode)return NULL;
    cg2_inode_info_t *ci = CG2_INFO(inode);
    if(!ci)return NULL;
    ci->kind = CG2_K_FILE;
    ci->fid  = fid;
    {
        //拷入所属目录的cgroup路径
        int pl = cgpath ? (int)strlen(cgpath) : 0;
        if(pl >= CG_PATH_MAX)pl = CG_PATH_MAX - 1;
        if(pl > 0)memcpy(ci->path, cgpath, (size_t)pl);
        ci->path[pl] = 0;
    }
    ci->children.prev = &ci->children;
    ci->children.next = &ci->children;
    inode->i_mode  = g_cg2_files[fid].mode;
    inode->i_uid   = 0;
    inode->i_gid   = 0;
    inode->i_size  = 0;
    inode->i_nlink = 1;
    inode->i_op    = NULL;
    inode->i_fop   = &g_cg2_file_fops;
    inode->i_state &= ~I_NEW;
    return inode;
}

//==================== 目录操作 ====================
static void cg2_link_child(struct inode *dir, struct dentry *dentry){
    cg2_inode_info_t *ci = CG2_INFO(dir);
    if(!ci || !dentry)return;
    if(dentry->d_fsnode.next)l_del(&dentry->d_fsnode);//已经在链上就先摘下来,避免重复挂
    l_add_tail(&dentry->d_fsnode, &ci->children);
}

static void cg2_unlink_child(struct inode *dir, struct dentry *dentry){
    (void)dir;
    if(dentry && dentry->d_fsnode.next)l_del(&dentry->d_fsnode);
}

static int cg2_find_file(const char *name, uint32_t len){
    for(int i = 0;i < CG2_NFILES;i ++){
        if(strlen(g_cg2_files[i].name) != len)continue;
        if(memcmp(g_cg2_files[i].name, name, len) == 0)return i;
    }
    return -1;
}

static struct dentry *cg2_lookup(struct inode *dir, struct dentry *dentry, unsigned flags){
    (void)flags;
    if(!dir || !dentry)return NULL;
    cg2_inode_info_t *ci = CG2_INFO(dir);
    if(!ci){
        d_add(dentry, NULL);
        return NULL;
    }
    if(ci->kind == CG2_K_DIR){
        //先查伪文件
        int fid = cg2_find_file(dentry->d_name, dentry->d_name_len);
        if(fid >= 0){
            struct inode *inode = cg2_iget_file(dir->i_sb, CG2_INO_FILE(dir->i_ino, (uint32_t)fid), (uint32_t)fid, ci->path);
            if(!inode){
                d_add(dentry, NULL);
                return NULL;
            }
            d_add(dentry, inode);
            Iput(inode);
            return dentry;
        }
        //再查子目录
        struct list_node *n;
        int guard = 0;
        for(n = ci->children.next;n != &ci->children && guard ++ < 65536;n = n->next){
            struct dentry *d = alias_dentry(n);
            if(!d->d_inode)continue;
            if(d->d_name_len == dentry->d_name_len &&
               memcmp(d->d_name, dentry->d_name, d->d_name_len) == 0){
                d_add(dentry, d->d_inode);
                return dentry;
            }
        }
    }
    d_add(dentry, NULL);//负缓存
    return NULL;
}

static int cg2_mkdir(struct inode *dir, struct dentry *dentry, uint16_t mode){
    if(!dir || !dentry)return -EINVAL;
    //不许用伪文件的名字建目录
    if(cg2_find_file(dentry->d_name, dentry->d_name_len) >= 0)return -EEXIST;
    struct super_block *sb = dir->i_sb;
    struct inode *inode = cg2_iget_dir(sb, sb->s_ino_next ++);
    if(!inode)return -ENOSPC;
    //拼接子目录的cgroup路径
    cg2_inode_info_t *pi = CG2_INFO(dir);
    cg2_inode_info_t *chi = CG2_INFO(inode);
    if(pi && chi){
        int pl = (int)strlen(pi->path);
        int nl = (int)dentry->d_name_len;
        if(nl > CG_PATH_MAX - 2 - pl)nl = CG_PATH_MAX - 2 - pl;
        if(nl < 0)nl = 0;
        memcpy(chi->path, pi->path, (size_t)pl);
        int off = pl;
        if(pl > 0)chi->path[off ++] = '/';
        memcpy(chi->path + off, dentry->d_name, (size_t)nl);
        chi->path[off + nl] = 0;
    }
    inode->i_mode = (uint16_t)((inode->i_mode & S_IFMT) | (mode & 07777));
    d_add(dentry, inode);
    Iput(inode);
    cg2_link_child(dir, dentry);
    dir->i_nlink ++;
    return 0;
}

static int cg2_dir_empty(struct inode *dir){
    cg2_inode_info_t *ci = CG2_INFO(dir);
    if(!ci)return 0;
    struct list_node *n;
    int guard = 0;
    for(n = ci->children.next;n != &ci->children && guard ++ < 65536;n = n->next){
        if(alias_dentry(n)->d_inode)return 0;
    }
    return 1;
}

static int cg2_rmdir(struct inode *dir, struct dentry *dentry){
    if(!dentry || !dentry->d_inode)return -ENOENT;
    if((dentry->d_inode->i_mode & S_IFMT) != S_IFDIR)return -ENOTDIR;
    if(!cg2_dir_empty(dentry->d_inode))return -ENOTEMPTY;
    cg2_unlink_child(dir, dentry);
    if(dentry->d_inode->i_nlink)dentry->d_inode->i_nlink --;
    if(dir->i_nlink > 1)dir->i_nlink --;
    d_invalidate(dentry);
    return 0;
}

//cgroupfs 不允许用户造普通文件/设备节点/硬链接
static int cg2_create(struct inode *dir, struct dentry *dentry, uint16_t mode){
    (void)dir; (void)dentry; (void)mode;
    return -EPERM;
}

static int cg2_unlink(struct inode *dir, struct dentry *dentry){
    (void)dir; (void)dentry;
    return -EPERM;
}

static int cg2_getattr(const struct path *path, struct stat *st){
    if(!path || !path->dentry || !path->dentry->d_inode)return -ENOENT;
    struct inode *inode = path->dentry->d_inode;
    memset(st, 0, sizeof(*st));
    st->st_ino     = inode->i_ino;
    st->st_mode    = inode->i_mode;
    st->st_nlink   = inode->i_nlink;
    st->st_uid     = inode->i_uid;
    st->st_gid     = inode->i_gid;
    st->st_size    = (int64_t)inode->i_size;
    st->st_blocks  = (int64_t)((inode->i_size + 511) / 512);
    st->st_blksize = 4096;
    st->st_atime   = inode->i_atime_s;
    st->st_mtime   = inode->i_mtime_s;
    st->st_ctime   = inode->i_ctime_s;
    return 0;
}

//==================== 文件操作 ====================
static int64_t cg2_read(struct file *f, char *buf, uint64_t len, uint64_t *pos){
    if(!f || !f->f_inode || !buf || !pos)return -EINVAL;
    cg2_inode_info_t *ci = CG2_INFO(f->f_inode);
    if(!ci || ci->kind != CG2_K_FILE)return -EISDIR;
    char tmp[1024];
    int n = cg2_gen(tmp, (int)sizeof(tmp), ci);
    if(n < 0)return n;
    if(*pos >= (uint64_t)n)return 0;
    uint64_t k = (uint64_t)n - *pos;
    if(k > len)k = len;
    memcpy(buf, tmp + *pos, (size_t)k);
    *pos += k;
    return (int64_t)k;
}

//只有成员登记与kill生效,其余写操作一律接受
static int64_t cg2_write(struct file *f, const char *buf, uint64_t len, uint64_t *pos){
    if(!f || !f->f_inode || !buf)return -EINVAL;
    cg2_inode_info_t *ci = CG2_INFO(f->f_inode);
    if(!ci || ci->kind != CG2_K_FILE)return -EISDIR;
    if(!g_cg2_files[ci->fid].writable)return -EPERM;
    if(ci->fid == CG2_F_PROCS || ci->fid == CG2_F_THREADS){
        //取行首的pid
        uint32_t pid = 0;
        int got = 0;
        for(uint64_t i = 0;i < len && i < 32;i ++){
            if(buf[i] >= '0' && buf[i] <= '9'){
                pid = pid * 10 + (uint32_t)(buf[i] - '0');
                got = 1;
            }else if(got)break;
        }
        if(!got)return -EINVAL;
        task_struct *t = TaskFind((pid_t)pid);
        char old[CG_PATH_MAX];
        old[0] = 0;
        if(t){
            int ol = (int)strlen(t->cg_path);
            if(ol >= CG_PATH_MAX)ol = CG_PATH_MAX - 1;
            memcpy(old, t->cg_path, (size_t)ol);
            old[ol] = 0;
            cg2_set_task_path(t, ci->path);
        }
        if(old[0] && strcmp(old, ci->path) != 0)Cg2NotifyEvents(old);
        if(t && strcmp(old, ci->path) != 0)Cg2NotifyEvents(ci->path);
    }else if(ci->fid == CG2_F_KILL){
        cg2_kill_all(ci->path);
    }
    if(pos)*pos += len;
    return (int64_t)len;
}

static int cg2_iterate(struct file *f, void *ctx, dir_emit_t emit){
    if(!f || !f->f_inode || !emit)return -EINVAL;
    struct inode *dir = f->f_inode;
    cg2_inode_info_t *ci = CG2_INFO(dir);
    if(!ci)return -ENOTDIR;
    int64_t off = 0;
    //先报伪文件
    for(int i = 0;i < CG2_NFILES;i ++){
        emit(ctx, g_cg2_files[i].name, (int)strlen(g_cg2_files[i].name),
             CG2_INO_FILE(dir->i_ino, (uint32_t)i), (int)(g_cg2_files[i].mode & S_IFMT), off ++);
    }
    //再报子目录
    struct list_node *n;
    int guard = 0;
    for(n = ci->children.next;n != &ci->children && guard ++ < 65536;n = n->next){
        struct dentry *d = alias_dentry(n);
        if(!d->d_inode)continue;
        emit(ctx, d->d_name, (int)d->d_name_len, d->d_inode->i_ino, (int)S_IFDIR, off ++);
    }
    return 0;
}

static const struct inode_operations g_cg2_dir_iops = {
    .lookup = cg2_lookup,
    .mkdir  = cg2_mkdir,
    .rmdir  = cg2_rmdir,
    .create = cg2_create,
    .unlink = cg2_unlink,
    .getattr= cg2_getattr,
};

static const struct file_operations g_cg2_dir_fops = {
    .iterate = cg2_iterate,
};

static const struct file_operations g_cg2_file_fops = {
    .read  = cg2_read,
    .write = cg2_write,
};

//==================== 挂载 ====================
uint32_t Cg2InodeSize(void){
    return (uint32_t)(sizeof(struct inode) + sizeof(cg2_inode_info_t));
}

const struct super_operations *Cg2SuperOps(void){ return NULL; }

/**
 * 建立 cgroup2 的超级块与根目录
 * @return 根 dentry(失败返回 NULL)
 */
struct dentry *Cg2FillSuper(struct super_block *sb){
    if(!sb)return NULL;
    sb->s_ino_next = 2;//1 号留给根目录
    struct inode *root = cg2_iget_dir(sb, 1);
    if(!root)return NULL;
    struct dentry *d = d_alloc(NULL, "/");
    if(!d){
        Iput(root);
        return NULL;
    }
    d_add(d, root);
    Iput(root);
    sb->s_root = d;
    sb->s_root_inode = root;
    return d;
}
