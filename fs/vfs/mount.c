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
#include <task.h>
#include <mm/kslab.h>
#include <print.h>

static struct mnt_namespace g_init_mntns;//初始挂载命名空间
static volatile uint64_t g_mount_seq = 1;//挂载表版本号,每次挂载表变化自增
static struct kmem_cache *g_mnt_cache;//挂载结构缓存
static struct kmem_cache *g_mntns_cache;//挂载命名空间缓存
static int g_mnt_ready;
static uint32_t g_mnt_id_next = 1;//下一个挂载编号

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

//初始化挂载子系统
static void mnt_init(void){
    if(g_mnt_ready)return;
    g_init_mntns.ns_list.prev = &g_init_mntns.ns_list;
    g_init_mntns.ns_list.next = &g_init_mntns.ns_list;
    g_init_mntns.ns_count = 0;
    g_init_mntns.ns_ref   = 1;
    g_mnt_cache   = KslabCreate("vfsmount", sizeof(struct vfsmount));
    g_mntns_cache = KslabCreate("mntns", sizeof(struct mnt_namespace));
    g_mnt_ready = 1;
}

//当前任务的挂载命名空间
struct mnt_namespace *MntNsCurrent(void){
    mnt_init();
    if(current_task && current_task->fs_mntns)return current_task->fs_mntns;
    return &g_init_mntns;
}

//分配一个空的挂载命名空间
struct mnt_namespace *MntNsAlloc(void){
    mnt_init();
    if(!g_mntns_cache)return NULL;
    struct mnt_namespace *ns = (struct mnt_namespace*)KslabZalloc(g_mntns_cache);
    if(!ns)return NULL;
    ns->ns_list.prev = &ns->ns_list;
    ns->ns_list.next = &ns->ns_list;
    ns->ns_count = 0;
    ns->ns_ref   = 1;
    return ns;
}

//按编号在命名空间里找挂载
static struct vfsmount *ns_find(struct mnt_namespace *ns, uint32_t id){
    struct list_node *pos;
    for(pos = ns->ns_list.next;pos != &ns->ns_list;pos = pos->next){
        struct vfsmount *m = (struct vfsmount*)((char*)pos - __builtin_offsetof(struct vfsmount, mnt_list));
        if(m->mnt_id == id)return m;
    }
    return NULL;
}

//复制一份挂载命名空间
struct mnt_namespace *MntNsClone(struct mnt_namespace *old){
    struct mnt_namespace *ns = MntNsAlloc();
    if(!ns)return NULL;
    if(!old)return ns;
    struct list_node *pos;
    //为每个挂载复制一份结构, 父指针先保留旧值
    for(pos = old->ns_list.next;pos != &old->ns_list;pos = pos->next){
        struct vfsmount *om = (struct vfsmount*)((char*)pos - __builtin_offsetof(struct vfsmount, mnt_list));
        struct vfsmount *nm = MntAlloc();
        if(!nm){ MntNsPut(ns); return NULL; }
        nm->mnt_sb         = om->mnt_sb;
        nm->mnt_root       = om->mnt_root;
        nm->mnt_flags      = om->mnt_flags;
        nm->mnt_id         = om->mnt_id;
        nm->mnt_ns         = ns;
        nm->mnt_mountpoint = om->mnt_mountpoint;
        nm->mnt_parent     = om->mnt_parent;
        l_add_tail(&nm->mnt_list, &ns->ns_list);
        ns->ns_count ++;
    }
    //把父指针换成新命名空间里的挂载, 并重建子挂载链
    for(pos = ns->ns_list.next;pos != &ns->ns_list;pos = pos->next){
        struct vfsmount *nm = (struct vfsmount*)((char*)pos - __builtin_offsetof(struct vfsmount, mnt_list));
        if(!nm->mnt_parent)continue;
        struct vfsmount *p = ns_find(ns, nm->mnt_parent->mnt_id);
        nm->mnt_parent = p;
        if(p)l_add_tail(&nm->mnt_child, &p->mnt_children);
    }
    return ns;
}

//引用计数加一
void MntNsGet(struct mnt_namespace *ns){
    if(ns)ns->ns_ref ++;
}

//引用计数减一, 归零则释放
void MntNsPut(struct mnt_namespace *ns){
    if(!ns || ns == &g_init_mntns)return;
    if(ns->ns_ref > 1){ ns->ns_ref --; return; }
    struct list_node *pos = ns->ns_list.next;
    while(pos != &ns->ns_list){
        struct vfsmount *m = (struct vfsmount*)((char*)pos - __builtin_offsetof(struct vfsmount, mnt_list));
        pos = pos->next;
        //清除共享 dentry 上指向本挂载的记录
        if(m->mnt_mountpoint && m->mnt_mountpoint->d_mounted == m){
            m->mnt_mountpoint->d_mounted = NULL;
            m->mnt_mountpoint->d_flags  &= ~DCACHE_MOUNTED;
        }
        l_del(&m->mnt_list);
        MntFree(m);
    }
    ns->ns_count = 0;
    ns->ns_ref   = 0;
    if(g_mntns_cache)KslabFree(g_mntns_cache, ns);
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
    return m;
}

//释放挂载结构
void MntFree(struct vfsmount *m){
    if(!m || !g_mnt_cache)return;
    KslabFree(g_mnt_cache, m);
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
    m->mnt_parent = NULL;
    m->mnt_mountpoint = NULL;
    m->mnt_id = g_mnt_id_next ++;
    struct mnt_namespace *ns = MntNsCurrent();
    m->mnt_ns = ns;
    l_add_tail(&m->mnt_list, &ns->ns_list);
    ns->ns_count ++;
    return m;
}

//把child挂到parent挂载的mountpoint目录上
int VfsAttachMount(struct vfsmount *parent, struct dentry *mountpoint,struct vfsmount *child){
    if(!parent || !mountpoint || !child)return -EINVAL;
    if(!parent->mnt_sb)return -EINVAL;
    if(!mountpoint->d_inode)return -ENOENT;//挂载点不存在
    if(mountpoint->d_inode->i_sb != parent->mnt_sb)return -EINVAL;
    if(child->mnt_parent)return -EBUSY;//已挂载
    for(struct vfsmount *p = parent;p;p = p->mnt_parent){
        if(p == child)return -EINVAL;
    }
    child->mnt_parent = parent;
    child->mnt_mountpoint = mountpoint;
    mountpoint->d_mounted = child;
    mountpoint->d_flags |= DCACHE_MOUNTED;
    l_add_tail(&child->mnt_child, &parent->mnt_children);
    return 0;
}

//卸载
int VfsDetachMount(struct vfsmount *m){
    if(!m)return -EINVAL;
    if(m->mnt_children.next != &m->mnt_children)return -EBUSY;//有子挂载
    //从父挂载移除
    if(m->mnt_mountpoint){
        m->mnt_mountpoint->d_mounted = NULL;
        m->mnt_mountpoint->d_flags  &= ~DCACHE_MOUNTED;
        l_del(&m->mnt_child);
        m->mnt_parent     = NULL;
        m->mnt_mountpoint = NULL;
    }
    l_del(&m->mnt_list);
    if(m->mnt_ns && m->mnt_ns->ns_count)m->mnt_ns->ns_count --;
    g_mount_seq ++;//挂载表变了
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

//遍历当前命名空间的所有挂载点
void VfsMountWalk(void (*cb)(struct vfsmount *m, void *ctx), void *ctx){
    if(!cb)return;
    struct mnt_namespace *ns = MntNsCurrent();
    struct list_node *pos;
    for(pos = ns->ns_list.next;pos != &ns->ns_list;pos = pos->next){
        struct vfsmount *m = (struct vfsmount*)((char*)pos - __builtin_offsetof(struct vfsmount, mnt_list));
        cb(m, ctx);
    }
}

//按文件系统根dentry反查它属于哪个挂载
struct vfsmount *VfsMountByRoot(struct dentry *root){
    if(!root)return NULL;
    struct mnt_namespace *ns = MntNsCurrent();
    struct list_node *pos;
    for(pos = ns->ns_list.next;pos != &ns->ns_list;pos = pos->next){
        struct vfsmount *m = (struct vfsmount*)((char*)pos - __builtin_offsetof(struct vfsmount, mnt_list));
        if(m->mnt_root == root)return m;
    }
    return NULL;
}

//在当前命名空间里找出挂在该目录上的挂载, 后挂的优先
struct vfsmount *MntLookupOn(struct dentry *mountpoint){
    if(!mountpoint)return NULL;
    struct mnt_namespace *ns = MntNsCurrent();
    struct vfsmount *found = NULL;
    struct list_node *pos;
    for(pos = ns->ns_list.next;pos != &ns->ns_list;pos = pos->next){
        struct vfsmount *m = (struct vfsmount*)((char*)pos - __builtin_offsetof(struct vfsmount, mnt_list));
        if(m->mnt_mountpoint == mountpoint && m->mnt_parent)found = m;
    }
    return found;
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
    return MntNsCurrent()->ns_count;
}

void VfsDumpMounts(void){
    struct mnt_namespace *ns = MntNsCurrent();
    printk(PRINTK_INFO"vfs: %u mount(s)", ns->ns_count);
    struct list_node *n;
    for(n = ns->ns_list.next;n != &ns->ns_list;n = n->next){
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
    if(!mountpoint->d_inode)return -ENOENT;//负缓存的dentry不能当挂载点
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
    }else if(strcmp(type, "ramfs") == 0 || strcmp(type, "tmpfs") == 0 || strcmp(type, "devpts") == 0){
        const char *nm = (strcmp(type, "devpts") == 0) ? "devpts" : "ramfs";
        sb = SuperAlloc(nm, 0x01021994, Ramfs2InodeSize(), Ramfs2SuperOps());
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
