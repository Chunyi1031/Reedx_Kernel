// SPDX-License-Identifier: GPL-2.0-only
/**
 * fs/vfs/file.c
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 * 打开文件描述符操作
 */
#include <vfs.h>
#include <mm/kslab.h>
#include <print.h>
#include <drives/cdev.h>
#include <drives/blkdev.h>

static struct kmem_cache *g_file_cache;//文件对象缓存
static spinlock_t g_file_lock = {0};
static uint32_t g_nr_files;//当前打开文件数量

static void file_init(void){
    if(!g_file_cache)g_file_cache = KslabCreate("file", sizeof(struct file));
}

//按设备号找bdev
static bdev_t *file_bdev(struct file *f){
    if(!f || !f->f_inode)return NULL;
    if((f->f_inode->i_mode & S_IFMT) != S_IFBLK)return NULL;
    uint32_t maj = MAJOR((uint32_t)f->f_inode->i_rdev);
    uint32_t min = MINOR((uint32_t)f->f_inode->i_rdev);
    for(int i = 0;i < BlkBdevCount();i ++){
        bdev_t *bd = BlkBdevAt(i);
        if(bd && bd->bd_major == maj && bd->bd_minor == min)return bd;
    }
    return NULL;
}

//块设备读
static int64_t blk_read(struct file *f, char *buf, uint64_t len, uint64_t *pos){
    bdev_t *bd = file_bdev(f);
    if(!bd)return 0;
    uint64_t total = bd->bd_nr_sectors * 512ULL;
    if(*pos >= total)return 0;
    if(len > total - *pos)len = total - *pos;
    if(!len)return 0;
    if(bdev_read(bd, *pos, buf, (uint32_t)len))return 0;
    *pos += len;
    return (int64_t)len;
}

//块设备写
static int64_t blk_write(struct file *f, const char *buf, uint64_t len, uint64_t *pos){
    bdev_t *bd = file_bdev(f);
    if(!bd)return 0;
    uint64_t total = bd->bd_nr_sectors * 512ULL;
    if(*pos >= total)return 0;
    if(len > total - *pos)len = total - *pos;
    if(!len)return 0;
    if(bdev_write(bd, *pos, buf, (uint32_t)len))return 0;
    *pos += len;
    return (int64_t)len;
}

static const struct file_operations g_blk_fops = {
    .read  = blk_read,
    .write = blk_write,
};

//打开后该用的读写操作表
const struct file_operations *FileOpsOf(struct inode *inode){
    if(!inode)return NULL;
    if((inode->i_mode & S_IFMT) == S_IFCHR)return ChrdevLookup((uint32_t)inode->i_rdev);
    if((inode->i_mode & S_IFMT) == S_IFBLK)return &g_blk_fops;
    return inode->i_fop;
}

//新建一个打开文件描述
struct file *FileAlloc(void){
    file_init();
    if(!g_file_cache)return NULL;
    struct file *f = (struct file*)KslabZalloc(g_file_cache);//分配描述符
    if(!f)return NULL;
    f->f_count = 1;
    uint64_t flags;
    spin_lock_irqsave(&g_file_lock, flags);
    g_nr_files ++;
    spin_unlock_irqrestore(&g_file_lock, flags);
    return f;
}

//增加引用计数
struct file *FileGet(struct file *f){
    if(!f)return NULL;
    uint64_t flags;
    spin_lock_irqsave(&g_file_lock, flags);
    f->f_count ++;
    spin_unlock_irqrestore(&g_file_lock, flags);
    return f;
}

//减少引用计数,归零则释放
void FilePut(struct file *f){
    if(!f)return;
    uint64_t flags;
    spin_lock_irqsave(&g_file_lock, flags);
    if(!f->f_count){
        spin_unlock_irqrestore(&g_file_lock, flags);
        printk(PRINTK_ERR"vfs: FilePut on a file with zero count");
        return;
    }
    f->f_count --;//减少
    int dead = (f->f_count == 0);
    if(dead && g_nr_files)g_nr_files --;
    spin_unlock_irqrestore(&g_file_lock, flags);
    if(!dead)return;
    //最后一个引用消失，归还打开时占用的目录项
    if(f->f_path.dentry){
        struct dentry *d = f->f_path.dentry;
        f->f_path.dentry = NULL;
        dput(d);
    }
    file_init();
    if(g_file_cache)KslabFree(g_file_cache, f);
}

uint32_t FileCount(void){
    return g_nr_files;
}
