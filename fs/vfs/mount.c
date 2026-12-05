// SPDX-License-Identifier: GPL-2.0-only
/**
 * fs/vfs/mount.c
 *
 * Copyright (C) 2026 Liu Chunyi
 *
 * 挂载树(mount tree)
 */
#include <vfs.h>
#include <fs.h>
#include <mm/kslab.h>
#include <print.h>
#include <task.h>

static struct list_node g_mount_list;
static uint32_t g_nr_mounts;//当前挂载数量
static volatile uint64_t g_mount_seq = 1;//挂载表版本号,每次挂载表变化自增
static struct kmem_cache *g_mnt_cache;//挂载结构缓存
static struct kmem_cache *g_ns_cache;//命名空间结构缓存
static uint32_t g_mnt_id_seq;//挂载唯一编号分配器
static int g_mnt_ready;

static inline void l_add_tail(struct list_node *n, struct list_node *head){
    n->prev = head->prev;
    n->next = head;
    head->prev->next = n;
    head->prev = n;
}
static inline void l_add_head(struct list_node *n, struct list_node *head){
    n->next = head->next;
    n->prev = head;
    head->next->prev = n;
    head->next = n;
}
static inline void l_del(struct list_node *n){
    n->prev->next = n->next;
    n->next->prev = n->prev;
    n->prev = n->next = NULL;
}

//初始化挂载子系统
static void mnt_init(void){
    if(g_mnt_ready)return;
    g_mount_list.prev = &g_mount_list;
    g_mount_list.next = &g_mount_list;
    g_nr_mounts = 0;
    g_mnt_cache = KslabCreate("vfsmount", sizeof(struct vfsmount));
    g_ns_cache = KslabCreate("mntns", sizeof(struct mnt_namespace));
    g_mnt_ready = 1;
}

//分配挂载结构
struct vfsmount *MntAlloc(void){
    mnt_init();
    if(!g_mnt_cache)return NULL;
    struct vfsmount *m = (struct vfsmount*)KslabZalloc(g_mnt_cache);
    if(!m)return NULL;
    m->mnt_list.prev = &m->mnt_list;
    m->mnt_list.next = &m->mnt_list;
    m->mnt_child.prev = &m->mnt_child;
    m->mnt_child.next = &m->mnt_child;
    m->mnt_children.prev = &m->mnt_children;
    m->mnt_children.next = &m->mnt_children;
    m->mnt_mp_node.prev = m->mnt_mp_node.next = NULL;
    m->mnt_ns_node.prev = m->mnt_ns_node.next = NULL;
    return m;
}

//释放挂载结构
void MntFree(struct vfsmount *m){
    if(!m || !g_mnt_cache)return;
    KslabFree(g_mnt_cache, m);
}

//全局挂载链头
struct list_node *VfsMountList(void){
    return &g_mount_list;
}

//内核挂载
struct vfsmount *VfsKernMount(struct super_block *sb, struct dentry *root, uint32_t flags){
    if(!sb)return NULL;
    mnt_init();
    struct vfsmount *m = MntAlloc();
    if(!m)return NULL;
    m->mnt_sb = sb;
    m->mnt_root = root;
    m->mnt_flags = flags;
    m->mnt_id = ++ g_mnt_id_seq;
    m->mnt_parent = NULL;
    m->mnt_mountpoint = NULL;
    l_add_tail(&m->mnt_list, &g_mount_list);
    g_nr_mounts ++;
    return m;
}

//把child挂到parent挂载的mountpoint目录上
int VfsAttachMount(struct vfsmount *parent, struct dentry *mountpoint,struct vfsmount *child){
    if(!parent || !mountpoint || !child)return -EINVAL;
    if(!parent->mnt_sb)return -EINVAL;
    if(!mountpoint->d_inode)return -ENOENT;//挂载点不存在
    if(mountpoint->d_inode->i_sb != parent->mnt_sb){
        printk(PRINTK_WARNING"AMNT sb-mismatch mp='%s' pid=%d", mountpoint->d_name, current_task?(int)current_task->pid:-1);
        return -EINVAL;
    }
    if(child->mnt_parent){
        printk(PRINTK_WARNING"AMNT already-mounted mp='%s' pid=%d", mountpoint->d_name, current_task?(int)current_task->pid:-1);
        return -EBUSY;//已挂载
    }
    for(struct vfsmount *p = parent;p;p = p->mnt_parent){
        if(p == child)return -EINVAL;
    }
    child->mnt_parent = parent;
    child->mnt_mountpoint = mountpoint;
    child->mnt_ns = MntNsCurrentId();//挂载归当前任务的命名空间
    l_add_head(&child->mnt_mp_node, &mountpoint->d_mounts);//新挂载在前
    mountpoint->d_flags |= DCACHE_MOUNTED;
    if(child->mnt_ns){
        struct mnt_namespace *ns = current_task ? current_task->fs_mntns : NULL;
        if(ns)l_add_tail(&child->mnt_ns_node, &ns->mounts);
    }
    l_add_tail(&child->mnt_child, &parent->mnt_children);
    return 0;
}

//卸载
int VfsDetachMount(struct vfsmount *m){
    if(!m)return -EINVAL;
    if(m->mnt_children.next != &m->mnt_children)return -EBUSY;//有子挂载
    //从父挂载移除
    if(m->mnt_mountpoint){
        l_del(&m->mnt_mp_node);
        if(m->mnt_mountpoint->d_mounts.next == &m->mnt_mountpoint->d_mounts)m->mnt_mountpoint->d_flags &= ~DCACHE_MOUNTED;
        l_del(&m->mnt_child);
        m->mnt_parent     = NULL;
        m->mnt_mountpoint = NULL;
    }
    if(m->mnt_ns_node.next)l_del(&m->mnt_ns_node);//从所属命名空间的链上摘下
    l_del(&m->mnt_list);
    if(g_nr_mounts)g_nr_mounts --;
    g_mount_seq ++;//挂载表变了
    if(m->mnt_root)dput(m->mnt_root);//还回根dentry引用
    MntFree(m);//释放挂载结构
    return 0;
}

//取当前挂载表版本号
uint64_t VfsMountSeq(void){
    return g_mount_seq;
}

//挂载表变化时递增版本号
void VfsMountSeqBump(void){
    g_mount_seq ++;
}

//遍历所有挂载点
void VfsMountWalk(void (*cb)(struct vfsmount *m, void *ctx), void *ctx){
    if(!cb)return;
    struct list_node *pos;
    for(pos = g_mount_list.next;pos != &g_mount_list;pos = pos->next){
        struct vfsmount *m = (struct vfsmount*)((char*)pos - __builtin_offsetof(struct vfsmount, mnt_list));
        cb(m, ctx);
    }
}

//当前任务的命名空间编号(没有就是启动命名空间0)
uint32_t MntNsCurrentId(void){
    if(current_task && current_task->fs_mntns)return current_task->fs_mntns->id;
    return 0;
}

//分配一个挂载命名空间
struct mnt_namespace *MntNsAlloc(void){
    mnt_init();
    if(!g_ns_cache)return NULL;
    static uint32_t next_id = 1;
    struct mnt_namespace *ns = (struct mnt_namespace*)KslabZalloc(g_ns_cache);
    if(!ns)return NULL;
    ns->id = next_id ++;
    if(!ns->id)ns->id = next_id ++;//绕开0
    ns->refs = 1;
    ns->mounts.prev = &ns->mounts;
    ns->mounts.next = &ns->mounts;
    return ns;
}

//引用命名空间
void MntNsGet(struct mnt_namespace *ns){
    if(ns)ns->refs ++;
}

//释放引用, 归零时回收该命名空间的所有挂载
void MntNsPut(struct mnt_namespace *ns){
    if(!ns)return;
    if(-- ns->refs)return;
    FsMountNsPrune(ns);//回收本命名空间的全部挂载(在全局锁内)
    KslabFree(g_ns_cache, ns);
}

//取当前任务在这个目录上可见的挂载(新挂载在前)
struct vfsmount *VfsPickMount(struct dentry *d){
    if(!d || d->d_mounts.next == &d->d_mounts)return NULL;
    uint32_t ns = MntNsCurrentId();
    for(struct list_node *n = d->d_mounts.next;n != &d->d_mounts;n = n->next){
        struct vfsmount *m = (struct vfsmount*)((uintptr_t)n - __builtin_offsetof(struct vfsmount, mnt_mp_node));
        if(m->mnt_ns == 0 || m->mnt_ns == ns)return m;
    }
    return NULL;
}

struct dentry *VfsDotDot(struct vfsmount **mnt_io, struct dentry *dentry){    if(!mnt_io || !dentry)return NULL;
    struct vfsmount *m = *mnt_io;
    while(m && m->mnt_parent && dentry == m->mnt_root){
        dentry = m->mnt_mountpoint;
        m = m->mnt_parent;
        if(!dentry)break;
    }
    *mnt_io = m;
    if(!dentry)return NULL;
    if(!dentry->d_parent)return dentry;
    return dentry->d_parent;
}

//已挂载数
uint32_t VfsMountCount(void){
    return g_nr_mounts;
}

void VfsDumpMounts(void){
    printk(PRINTK_INFO"vfs: %u mount(s)", g_nr_mounts);
    struct list_node *n;
    for(n = g_mount_list.next;n != &g_mount_list;n = n->next){
        struct vfsmount *m = (struct vfsmount*)((uintptr_t)n - __builtin_offsetof(struct vfsmount, mnt_list));
        printk(PRINTK_INFO"  %s%s magic=%llx flags=%x",
               m->mnt_sb ? m->mnt_sb->s_type_name : "?",
               m->mnt_parent ? " (attached)" : " (root)",
               m->mnt_sb ? m->mnt_sb->s_magic : 0, m->mnt_flags);
    }
}

//在mountpoint上挂一个新的内存文件系统
int VfsMountNew(struct vfsmount *parent, struct dentry *mountpoint, const char *type){
    //检查参数与挂载点
    if(!parent || !mountpoint || !type)return -EINVAL;
    if((mountpoint->d_inode->i_mode & S_IFMT) != S_IFDIR)return -ENOTDIR;
    if(strcmp(type, "proc") == 0)type = "procfs";
    //新建一个超级块,并把它的根目录dentry建出来
    struct super_block *sb = NULL;
    struct dentry *root = NULL;
    if(strcmp(type, "devtmpfs") == 0){
        sb = SuperAlloc("devtmpfs", 0x1373, DevFsInodeSize(), DevFsSuperOps());
        if(!sb)return -ENOMEM;
        root = DevFsFillSuper(sb);
    }else if(strcmp(type, "procfs") == 0){
        sb = SuperAlloc("procfs", 0x9FA0, ProcFsInodeSize(), ProcFsSuperOps());
        if(!sb)return -ENOMEM;
        root = ProcFsFillSuper(sb);
    }else if(strcmp(type, "sysfs") == 0){
        sb = SuperAlloc("sysfs", 0x62656572, SysFsInodeSize(), SysFsSuperOps());
        if(!sb)return -ENOMEM;
        root = SysFsFillSuper(sb);
    }else if(strcmp(type, "cgroup2") == 0){
        sb = SuperAlloc("cgroup2", 0x63677270, Cg2InodeSize(), Cg2SuperOps());
        if(!sb)return -ENOMEM;
        root = Cg2FillSuper(sb);
    }else if(strcmp(type, "ramfs") == 0 || strcmp(type, "tmpfs") == 0){
        sb = SuperAlloc("ramfs", 0x01021994, Ramfs2InodeSize(), Ramfs2SuperOps());
        if(!sb)return -ENOMEM;
        root = Ramfs2FillSuper(sb);
    }else{
        return -ENODEV;
    }
    if(!root)return -ENOMEM;
    //先把新文件系统挂成一棵独立的挂载树,再挂到mountpoint下面
    struct vfsmount *m = VfsKernMount(sb, root, 0);
    if(!m)return -ENOMEM;
    int r = VfsAttachMount(parent, mountpoint, m);
    if(r)VfsDetachMount(m);//挂载失败要回收刚建的挂载树
    else g_mount_seq ++;//挂载表变了
    return r;
}
