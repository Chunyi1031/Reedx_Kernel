// SPDX-License-Identifier: GPL-2.0-only
/**
 * fs/devfs.c
 *
 * Copyright (C) 2026 Liu Chunyi
 *
 * devtmpfs
 * 
 * 由DeepSeek V4.1 Flash生成
 */
#include <vfs.h>
#include <fs.h>
#include <print.h>
#include <drives/cdev.h>

#define DEVFS_MAX_NODES 256//最多记节点数

static const struct inode_operations g_devfs_dir_iops;//目录操作表
static const struct inode_operations g_devfs_node_iops;//设备节点操作表
static const struct inode_operations g_devfs_link_iops;//符号链接操作表
static const struct file_operations  g_devfs_dir_fops;//目录遍历操作表

//一个设备节点
typedef struct devfs_node {
    char     name[NAMELEN_MAX + 1];//节点名
    char     target[NAMELEN_MAX + 1];//符号链接目标
    uint16_t mode;                 //类型位 + 权限位
    uint32_t dev;                  //主/次设备号
    uint32_t uid;                  //属主
    uint32_t gid;                  //属组
    int      parent;               //父目录节点下标(-1=根)
    _Bool    used;                 //这个槽位有没有用
} devfs_node_t;

//开机就准备好的节点
static const struct {
    const char *name;
    uint16_t    mode;
    uint32_t    dev;
} g_devfs_predef[] = {
    { "console", S_IFCHR | 0600, MKDEV(5, 1) },
    { "tty0",    S_IFCHR | 0620, MKDEV(4, 0) },
    { "tty1",    S_IFCHR | 0620, MKDEV(4, 1) },
    { "tty2",    S_IFCHR | 0620, MKDEV(4, 2) },
    { "tty3",    S_IFCHR | 0620, MKDEV(4, 3) },
    { "tty4",    S_IFCHR | 0620, MKDEV(4, 4) },
    { "tty5",    S_IFCHR | 0620, MKDEV(4, 5) },
    { "tty6",    S_IFCHR | 0620, MKDEV(4, 6) },
    { "tty",     S_IFCHR | 0666, MKDEV(5, 0) },
    { "null",    S_IFCHR | 0666, MKDEV(1, 3) },
    { "zero",    S_IFCHR | 0666, MKDEV(1, 5) },
    { "full",    S_IFCHR | 0666, MKDEV(1, 7) },
    { "ptmx",    S_IFCHR | 0666, MKDEV(5, 2) },
    { "ttyS0",   S_IFCHR | 0600, MKDEV(4, 64) },
    { "kmsg",    S_IFCHR | 0600, MKDEV(1, 11) },
    { "random",  S_IFCHR | 0666, MKDEV(1, 8) },
    { "urandom", S_IFCHR | 0666, MKDEV(1, 9) },
    { "shm",     S_IFDIR | 01777, 0 },
    { "pts",     S_IFDIR | 0755, 0 },
};
#define DEVFS_NPREDEF ((int)(sizeof(g_devfs_predef) / sizeof(g_devfs_predef[0])))

static devfs_node_t g_devfs_nodes[DEVFS_MAX_NODES];
static int          g_devfs_count;//已经占用的节点数

//开机后由内核注册的额外节点
#define DEVFS_MAX_EXTRA 32
static struct {
    char     path[NAMELEN_MAX + 1];//绝对路径
    char     target[NAMELEN_MAX + 1];//符号链接目标
    uint16_t mode;                  //类型位
    uint32_t dev;                   //设备号
} g_devfs_extra[DEVFS_MAX_EXTRA];
static int g_devfs_nextra;

#define DEVFS_INO_ROOT 1
#define DEVFS_INO(idx) ((uint64_t)((idx) + 2))

//注册一个额外节点
void DevFsRegister(const char *path, uint16_t mode, uint32_t dev, const char *target){
    if(!path || g_devfs_nextra >= DEVFS_MAX_EXTRA)return;
    for(int i = 0; i < g_devfs_nextra; i ++){
        if(strcmp(g_devfs_extra[i].path, path) == 0){
            g_devfs_extra[i].mode = mode;
            g_devfs_extra[i].dev = dev;
            if(target)strncpy(g_devfs_extra[i].target, target, NAMELEN_MAX);
            else g_devfs_extra[i].target[0] = 0;
            return;
        }
    }
    strncpy(g_devfs_extra[g_devfs_nextra].path, path, NAMELEN_MAX);
    g_devfs_extra[g_devfs_nextra].mode = mode;
    g_devfs_extra[g_devfs_nextra].dev = dev;
    if(target)strncpy(g_devfs_extra[g_devfs_nextra].target, target, NAMELEN_MAX);
    else g_devfs_extra[g_devfs_nextra].target[0] = 0;
    g_devfs_nextra ++;
}

//按父目录下标+名字找节点
static int devfs_find_child(int parent, const char *name, uint32_t namelen){
    for(int i = 0;i < g_devfs_count;i ++){
        if(!g_devfs_nodes[i].used)continue;
        if(g_devfs_nodes[i].parent != parent)continue;
        const char *n = g_devfs_nodes[i].name;
        if(strlen(n) != namelen)continue;
        if(memcmp(n, name, namelen) == 0)return i;
    }
    return -1;
}

//目录inode对应的节点下标
static int devfs_dir_index(const struct inode *dir){
    if(!dir)return -1;
    if(dir->i_ino == DEVFS_INO_ROOT)return -1;
    uint64_t idx = dir->i_ino - DEVFS_INO(0);
    if(idx >= (uint64_t)g_devfs_count)return -1;
    return (int)idx;
}

//改属性
static int devfs_setattr(struct dentry *d, void *iattr){
    if(!d || !d->d_inode || !iattr)return -ENOENT;
    struct inode *ino = d->d_inode;
    struct iattr *ia = (struct iattr*)iattr;
    devfs_node_t *n = NULL;
    if(ino->i_ino >= DEVFS_INO(0) && (ino->i_ino - DEVFS_INO(0)) < (uint64_t)g_devfs_count)
        n = &g_devfs_nodes[ino->i_ino - DEVFS_INO(0)];
    if(ia->ia_valid & ATTR_MODE){
        ino->i_mode = (uint16_t)((ino->i_mode & S_IFMT) | (ia->ia_mode & 07777));
        if(n)n->mode = ino->i_mode;
    }
    if(ia->ia_valid & ATTR_UID){
        ino->i_uid = ia->ia_uid;
        if(n)n->uid = ia->ia_uid;
    }
    if(ia->ia_valid & ATTR_GID){
        ino->i_gid = ia->ia_gid;
        if(n)n->gid = ia->ia_gid;
    }
    return 0;
}

//按节点表建inode
static struct inode *devfs_iget(struct super_block *sb, int idx){
    if(idx < 0 || idx >= g_devfs_count)return NULL;
    devfs_node_t *n = &g_devfs_nodes[idx];
    struct inode *inode = IgetLocked(sb, DEVFS_INO(idx));
    if(!inode)return NULL;
    inode->i_mode  = n->mode;
    inode->i_uid   = n->uid;
    inode->i_gid   = n->gid;
    inode->i_nlink = 1;
    inode->i_size  = 0;
    inode->i_rdev  = n->dev;
    inode->i_op    = &g_devfs_node_iops;//只用来改属性
    inode->i_fop   = NULL;//打开时按主/次设备号去 cdev 表找驱动
    //符号链接节点
    if((n->mode & S_IFMT) == S_IFLNK){
        inode->i_size = (uint64_t)strlen(n->target);
        inode->i_op = &g_devfs_link_iops;
        inode->i_fop = NULL;
    }
    //目录节点
    if((n->mode & S_IFMT) == S_IFDIR){
        inode->i_nlink = 2;
        inode->i_rdev  = 0;
        inode->i_op    = &g_devfs_dir_iops;
        inode->i_fop   = &g_devfs_dir_fops;
    }
    inode->i_state &= ~I_NEW;
    return inode;
}

//查一个名字: 命中就建出 inode
static struct dentry *devfs_lookup(struct inode *dir, struct dentry *dentry, unsigned flags){
    (void)flags;
    int parent = devfs_dir_index(dir);
    int idx = devfs_find_child(parent, dentry->d_name, dentry->d_name_len);
    if(idx < 0){
        d_add(dentry, NULL);//负缓存
        return NULL;
    }
    struct inode *inode = devfs_iget(dir->i_sb, idx);
    if(!inode){
        d_add(dentry, NULL);
        return NULL;
    }
    d_add(dentry, inode);
    Iput(inode);//d_add 已经替 dentry 拿了一份引用
    return dentry;
}

//遍历目录
static int devfs_iterate(struct file *f, void *ctx,int (*emit)(void *ctx, const char *name, int namelen,uint64_t ino, int type, int64_t next_off)){
    if(!f || !f->f_inode || !emit)return -EINVAL;
    int parent = devfs_dir_index(f->f_inode);
    for(int i = 0;i < g_devfs_count;i ++){
        if(!g_devfs_nodes[i].used)continue;
        if(g_devfs_nodes[i].parent != parent)continue;
        const char *n = g_devfs_nodes[i].name;
        int len = (int)strlen(n);
        emit(ctx, n, len, DEVFS_INO(i), (int)(g_devfs_nodes[i].mode & S_IFMT), i);
    }
    return 0;
}

//建一个设备节点
static int devfs_mknod(struct inode *dir, struct dentry *dentry, uint16_t mode, uint64_t rdev){
    if(!dir || !dentry)return -EINVAL;
    if(g_devfs_count >= DEVFS_MAX_NODES)return -ENOSPC;
    int len = (int)dentry->d_name_len;
    if(len <= 0 || len > NAMELEN_MAX)return -ENAMETOOLONG;
    int parent = devfs_dir_index(dir);
    if(devfs_find_child(parent, dentry->d_name, dentry->d_name_len) >= 0)return -EEXIST;
    int idx = g_devfs_count;
    devfs_node_t *n = &g_devfs_nodes[idx];
    memset(n, 0, sizeof(*n));
    memcpy(n->name, dentry->d_name, (size_t)len);
    n->mode = (uint16_t)(mode & (S_IFMT | 07777));
    n->dev  = (uint32_t)rdev;
    n->parent = parent;
    n->used = true;    g_devfs_count ++;
    struct inode *inode = devfs_iget(dir->i_sb, idx);
    if(!inode)return -EIO;
    d_add(dentry, inode);
    Iput(inode);
    return 0;
}

//建一个目录节点
static int devfs_mkdir(struct inode *dir, struct dentry *dentry, uint16_t mode){
    return devfs_mknod(dir, dentry, (uint16_t)(S_IFDIR | (mode & 07777)), 0);
}

//读符号链接目标
static int devfs_get_link(struct dentry *dentry, struct inode *inode, const char **target){
    (void)dentry;
    if(!inode)return -EINVAL;
    uint64_t idx = inode->i_ino - DEVFS_INO(0);
    if(idx >= (uint64_t)g_devfs_count)return -EINVAL;
    *target = g_devfs_nodes[idx].target;
    return 0;
}

//建一个符号链接
static int devfs_symlink(struct inode *dir, struct dentry *dentry, const char *target){
    if(!dir || !dentry || !target)return -EINVAL;
    if(g_devfs_count >= DEVFS_MAX_NODES)return -ENOSPC;
    int len = (int)dentry->d_name_len;
    if(len <= 0 || len > NAMELEN_MAX)return -ENAMETOOLONG;
    int parent = devfs_dir_index(dir);
    if(devfs_find_child(parent, dentry->d_name, dentry->d_name_len) >= 0)return -EEXIST;
    int idx = g_devfs_count;
    devfs_node_t *n = &g_devfs_nodes[idx];
    memset(n, 0, sizeof(*n));
    memcpy(n->name, dentry->d_name, (size_t)len);
    strncpy(n->target, target, NAMELEN_MAX);
    n->mode = (uint16_t)(S_IFLNK | 0777);
    n->parent = parent;
    n->used = true;    g_devfs_count ++;
    struct inode *inode = devfs_iget(dir->i_sb, idx);
    if(!inode)return -EIO;
    d_add(dentry, inode);
    Iput(inode);
    return 0;
}

//改名/移动节点
static int devfs_rename(struct inode *odir, struct dentry *odent, struct inode *ndir, struct dentry *ndent){
    struct inode *inode = odent ? odent->d_inode : NULL;
    if(!inode)return -ENOENT;
    uint64_t idx = inode->i_ino - DEVFS_INO(0);
    if(idx >= (uint64_t)g_devfs_count)return -EINVAL;
    devfs_node_t *n = &g_devfs_nodes[idx];
    if(!n->used)return -ENOENT;
    int nparent = devfs_dir_index(ndir);
    if(ndent->d_inode)return -EEXIST;
    uint32_t nlen = ndent->d_name_len;
    if(nlen <= 0 || nlen > NAMELEN_MAX)return -ENAMETOOLONG;
    if(devfs_find_child(nparent, ndent->d_name, nlen) >= 0)return -EEXIST;
    memcpy(n->name, ndent->d_name, nlen);
    n->name[nlen] = 0;
    n->parent = nparent;
    d_invalidate(odent);
    d_add(ndent, inode);
    return 0;
}

static const struct inode_operations g_devfs_dir_iops = {
    .lookup = devfs_lookup,
    .mknod  = devfs_mknod,
    .mkdir  = devfs_mkdir,
    .symlink = devfs_symlink,
    .rename  = devfs_rename,
    .setattr = devfs_setattr,
};

static const struct inode_operations g_devfs_node_iops = {
    .setattr = devfs_setattr,
};

static const struct inode_operations g_devfs_link_iops = {
    .get_link = devfs_get_link,
    .setattr = devfs_setattr,
};

static const struct file_operations g_devfs_dir_fops = {
    .iterate = devfs_iterate,
};

//==================== 挂载 ====================

uint32_t DevFsInodeSize(void){
    return (uint32_t)sizeof(struct inode);
}

const struct super_operations *DevFsSuperOps(void){
    return NULL;//没有需要随卸载回收的东西
}

//追加一个节点
static int devfs_add_node(int parent, const char *name, uint16_t mode, uint32_t dev, const char *target){
    if(g_devfs_count >= DEVFS_MAX_NODES)return -1;
    int len = (int)strlen(name);
    if(len <= 0 || len > NAMELEN_MAX)return -1;
    if(devfs_find_child(parent, name, (uint32_t)len) >= 0)return -1;
    devfs_node_t *n = &g_devfs_nodes[g_devfs_count];
    memset(n, 0, sizeof(*n));
    memcpy(n->name, name, (size_t)len);
    n->mode = mode;
    n->dev  = dev;
    n->parent = parent;
    if(target)strncpy(n->target, target, NAMELEN_MAX);
    n->used = true;
    return g_devfs_count ++;
}

//把额外注册的路径逐级建出来
static void devfs_add_extra(void){
    for(int i = 0;i < g_devfs_nextra;i ++){
        const char *p = g_devfs_extra[i].path;
        if(!p[0])continue;
        //绝对路径, 跳过开头的 '/'
        int parent = -1;
        const char *seg = p + 1;
        while(*seg){
            const char *slash = strchr(seg, '/');
            int len = slash ? (int)(slash - seg) : (int)strlen(seg);
            if(len <= 0){ seg = slash + 1; continue; }
            char name[NAMELEN_MAX + 1];
            memcpy(name, seg, (size_t)len);
            name[len] = 0;
            int idx = devfs_find_child(parent, name, (uint32_t)len);
            if(idx < 0){
                //中间段一律先建目录
                if(!slash){
                    idx = devfs_add_node(parent, name, g_devfs_extra[i].mode, g_devfs_extra[i].dev, g_devfs_extra[i].target);
                }else{
                    idx = devfs_add_node(parent, name, (uint16_t)(S_IFDIR | 0755), 0, NULL);
                }
                if(idx < 0)break;
            }
            parent = idx;
            if(!slash)break;
            seg = slash + 1;
        }
    }
}

//建立devtmpfs的超级块与根目录
struct dentry *DevFsFillSuper(struct super_block *sb){
    if(!sb)return NULL;
    //先把预置节点填进表里
    g_devfs_count = 0;
    memset(g_devfs_nodes, 0, sizeof(g_devfs_nodes));
    for(int i = 0;i < DEVFS_NPREDEF && i < DEVFS_MAX_NODES;i ++){
        devfs_node_t *n = &g_devfs_nodes[i];
        int len = (int)strlen(g_devfs_predef[i].name);
        memcpy(n->name, g_devfs_predef[i].name, (size_t)len);
        n->mode = g_devfs_predef[i].mode;
        n->dev  = g_devfs_predef[i].dev;
        n->parent = -1;
        n->used = true;
        g_devfs_count ++;
    }
    devfs_add_extra();//再建内核注册的块设备
    //根目录 inode
    struct inode *root = IgetLocked(sb, DEVFS_INO_ROOT);
    if(!root)return NULL;
    root->i_mode  = (uint16_t)(S_IFDIR | 0755);
    root->i_uid   = 0;
    root->i_gid   = 0;
    root->i_nlink = 2;
    root->i_op    = &g_devfs_dir_iops;
    root->i_fop   = &g_devfs_dir_fops;
    root->i_state &= ~I_NEW;
    struct dentry *d = d_alloc(NULL, "/");
    if(!d)return NULL;
    d_add(d, root);
    Iput(root);//dentry 持有引用
    sb->s_root = d;
    sb->s_root_inode = root;
    return d;
}
