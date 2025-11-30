#define _XOPEN_SOURCE 700

#include "newfs.h"
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <time.h>

// new-change12 文件系统核心实现
/*
 * newfs.c: 基于 FUSE 的简化文件系统实现
 * - 定义全局状态、挂载/卸载及 FUSE 操作回调。
 * - 采用固定大小的 inode/data 配额以降低复杂度，便于教学演示。
 * - 通过位图管理 inode/data，占用与释放均需维护一致性。
 */
/******************************************************************************
* SECTION: 宏定义
*******************************************************************************/
#define OPTION(t, p)        { t, offsetof(struct custom_options, p), 1 }

/******************************************************************************
* SECTION: 全局变量
*******************************************************************************/
static const struct fuse_opt option_spec[] = {		/* 用于FUSE文件系统解析参数 */
	OPTION("--device=%s", device),
	FUSE_OPT_END
};

// new-change13 全局变量定义
/* 运行时挂载选项与超级块的内存镜像，供各模块共享 */
struct custom_options newfs_options;			 /* 全局选项 */
struct newfs_super newfs_super; 

/*
 * 宏定义：简化对超级块中成员的访问
 * 
 * NEWFS_DRIVER(): 获取底层驱动的文件描述符 (fd)
 * NEWFS_IO_SZ(): 获取底层驱动的IO单元大小 (通常为扇区大小，如 512 字节)
 * NEWFS_DISK_SZ(): 获取磁盘的总大小
 */
#define NEWFS_DRIVER() (newfs_super.fd)
#define NEWFS_GET_IO_SIZE() (newfs_super.sz_io)
#define NEWFS_GET_DISK_SIZE() (newfs_super.sz_disk)

/*
 * 宏定义：计算 Inode 和 Data Block 的磁盘偏移量
 * 
 * NEWFS_INO_OFS(ino): 根据 Inode 编号 (ino) 计算其在磁盘上的字节偏移量。
 *   计算公式：超级块中记录的数据区起始偏移 (data_offset) + 
 *             该 Inode 之前所有文件占用的空间大小。
 *   注意：本实验为了简化，采用"索引分配"的变体或"连续分配"的简化版，
 *         每个文件（包括目录）固定占用 NEWFS_INODE_PER_FILE 个 Inode 块
 *         和 NEWFS_DATA_PER_FILE 个数据块。
 *         这是一个非常简化的假设，实际文件系统通常动态分配块。
 * 
 * NEWFS_DATA_OFS(ino): 根据 Inode 编号 (ino) 计算其数据区在磁盘上的字节偏移量。
 *   计算公式：该文件的 Inode 起始偏移 + Inode 结构本身占用的空间大小。
 */
#define NEWFS_INO_OFS(ino)                (newfs_super.data_offset + (ino) * NEWFS_BLKS_SZ((\
                                        NEWFS_INODE_PER_FILE + NEWFS_DATA_PER_FILE)))
#define NEWFS_DATA_OFS(ino)               (NEWFS_INO_OFS(ino) + NEWFS_BLKS_SZ(NEWFS_INODE_PER_FILE))

/*
 * 宏定义：判断 Inode 类型
 * 
 * NEWFS_IS_DIR(pinode): 判断是否为目录
 * NEWFS_IS_REG(pinode): 判断是否为普通文件
 */
#define NEWFS_IS_DIR(pinode)              (pinode->dentry->ftype == NEWFS_DIR)
#define NEWFS_IS_REG(pinode)              (pinode->dentry->ftype == NEWFS_REG_FILE)

/******************************************************************************
* SECTION: Helper Functions Declarations
*******************************************************************************/
int newfs_driver_read(int offset, uint8_t *out_content, int size);
int newfs_driver_write(int offset, uint8_t *in_content, int size);
struct newfs_inode* newfs_alloc_inode(struct newfs_dentry * dentry);
int newfs_sync_inode(struct newfs_inode * inode);
struct newfs_inode* newfs_read_inode(struct newfs_dentry * dentry, int ino);
struct newfs_dentry* newfs_lookup(const char * path, boolean * is_find, boolean* is_root);
int newfs_mount(struct custom_options options);

/*
 * 辅助函数：创建一个新的目录项 (Dentry)
 * 
 * fname: 文件名
 * ftype: 文件类型 (目录或普通文件)
 * 
 * 作用：在内存中分配并初始化一个新的 newfs_dentry 结构体。
 * 注意：这里只是在内存中创建结构，并未写入磁盘，也未分配 Inode。
 */
static inline struct newfs_dentry* new_dentry(char * fname, NEWFS_FILE_TYPE ftype) {
    struct newfs_dentry * dentry = (struct newfs_dentry *)calloc(1, sizeof(struct newfs_dentry));
    memset(dentry, 0, sizeof(struct newfs_dentry));
    NEWFS_ASSIGN_FNAME(dentry, fname);
    dentry->ftype   = ftype;
    dentry->ino     = -1;
    dentry->inode   = NULL;
    dentry->parent  = NULL;
    dentry->brother = NULL;                                            
    return dentry;
}

/******************************************************************************
* SECTION: Helper Functions Implementation
*******************************************************************************/
/*
 * 辅助函数：计算路径的层级深度
 * 
 * 例如：
 * "/" -> 0
 * "/a" -> 1
 * "/a/b" -> 2
 * 
 * 作用：用于路径查找时的循环控制。
 */
int newfs_calc_lvl(const char * path) {
    char* str = (char*)path;
    int   lvl = 0;
    if (strcmp(path, "/") == 0) {
        return lvl;
    }
    while (*str != '\0') {
        if (*str == '/') {
            lvl++;
        }
        str++;
    }
    return lvl;
}

/*
 * 辅助函数：从路径中提取文件名
 * 
 * 例如：输入 "/home/user/test.txt"，返回 "test.txt"
 * 实现原理：查找最后一个 '/' 字符，返回其后的字符串。
 */
char* newfs_get_fname(const char* path) {
    char ch = '/';
    char *q = strrchr(path, ch) + 1;
    return q;
}

/* 
 * 从驱动读取数据
 * offset: 读取偏移量
 * out_content: 输出缓冲区
 * size: 读取大小
 */
/* 从驱动读取数据（处理块对齐） */
int newfs_driver_read(int offset, uint8_t *out_content, int size) {
    /* 计算对齐偏移和大小 */
    int      offset_aligned = NEWFS_ROUND_DOWN(offset, NEWFS_GET_IO_SIZE());
    int      bias           = offset - offset_aligned;
    int      size_aligned   = NEWFS_ROUND_UP((size + bias), NEWFS_GET_IO_SIZE());
    uint8_t* temp_content   = (uint8_t*)calloc(1, size_aligned);
    uint8_t* cur            = temp_content;
    
    /* 循环读取数据块 */
    ddriver_seek(NEWFS_DRIVER(), offset_aligned, SEEK_SET);
    for (int blocks_remaining = size_aligned; blocks_remaining > 0; blocks_remaining -= NEWFS_GET_IO_SIZE())
    {
        ddriver_read(NEWFS_DRIVER(), (char*)cur, NEWFS_GET_IO_SIZE());
        cur += NEWFS_GET_IO_SIZE();
    }
    /* 拷贝有效数据 */
    memcpy(out_content, temp_content + bias, size);
    free(temp_content);
    return NEWFS_ERROR_NONE;
}

/* 
 * 向驱动写入数据
 * offset: 写入偏移量
 * in_content: 输入缓冲区
 * size: 写入大小
 */
/* 向驱动写入数据（Read-Modify-Write） */
int newfs_driver_write(int offset, uint8_t *in_content, int size) {
    /* 计算对齐偏移和大小 */
    int      offset_aligned = NEWFS_ROUND_DOWN(offset, NEWFS_GET_IO_SIZE());
    int      bias           = offset - offset_aligned;
    int      size_aligned   = NEWFS_ROUND_UP((size + bias), NEWFS_GET_IO_SIZE());
    uint8_t* temp_content   = (uint8_t*)calloc(1, size_aligned);
    uint8_t* cur            = temp_content;
    
    /* 读出原有数据 */
    newfs_driver_read(offset_aligned, temp_content, size_aligned);
    /* 更新缓冲区 */
    memcpy(temp_content + bias, in_content, size);
    
    /* 写回驱动 */
    ddriver_seek(NEWFS_DRIVER(), offset_aligned, SEEK_SET);
    for (int blocks_remaining = size_aligned; blocks_remaining > 0; blocks_remaining -= NEWFS_GET_IO_SIZE())
    {
        ddriver_write(NEWFS_DRIVER(), (char*)cur, NEWFS_GET_IO_SIZE());
        cur += NEWFS_GET_IO_SIZE();
    }

    free(temp_content);
    return NEWFS_ERROR_NONE;
}

/*
 * 辅助函数：在位图中查找空闲位
 * 
 * bitmap: 位图数组
 * bitmap_size: 位图大小（字节数）
 * 
 * 返回值：成功返回位索引，失败返回-1
 * 
 * 作用：通用的位图扫描函数，用于查找第一个空闲位并标记占用。
 */
int newfs_find_free_bit(uint8_t* bitmap, int bitmap_size) {
    int byte_idx = 0;
    int bit_idx  = 0;
    int bit_pos  = 0;
    
    /* 扫描位图寻找空闲位 */
    for (byte_idx = 0; byte_idx < bitmap_size; byte_idx++) {
        for (bit_idx = 0; bit_idx < UINT8_BITS; bit_idx++) {
            /* 找到空闲位 */
            if ((bitmap[byte_idx] & (0x1 << bit_idx)) == 0) {
                /* 标记占用 */
                bitmap[byte_idx] |= (0x1 << bit_idx);
                return bit_pos;
            }
            bit_pos++;
        }
    }
    
    /* 分配失败，位图已满 */
    return -1;
}

/*
 * 分配一个数据块
 * 
 * 返回值：成功返回数据块编号，失败返回-1
 * 
 * 作用：扫描数据块位图，找到第一个空闲的数据块，标记为占用并返回其编号。
 *       这是实现按需分配的核心函数。
 */
int newfs_alloc_data_block() {
    return newfs_find_free_bit(newfs_super.map_data, 
                              NEWFS_BLKS_SZ(newfs_super.map_data_blks));
}

/*
 * 辅助函数：将目录项插入到 Inode 的子节点链表中
 * 
 * inode: 父目录的 Inode
 * dentry: 新创建的子目录项
 * 
 * 作用：维护内存中的目录树结构。采用头插法将新 dentry 插入链表。
 *       同时，按需为目录分配数据块（用于存储子文件的 dentry_d）。
 */
int newfs_alloc_dentry(struct newfs_inode* inode, struct newfs_dentry* dentry) {
    /* 
     * 按需分配数据块的逻辑：
     * 目录的数据块用于存放子文件的 dentry_d 结构。
     * 每次添加新的子目录项时，检查是否需要分配新的数据块。
     * 这里简化处理：只在第一次添加子目录项时分配数据块。
     * 
     * 根据实验原理：
     * "对于目录文件，则需要申请数据块，来存放子文件的 dentry_d"
     * "当文件需要新的数据块来写内容的时候才分配"
     */
    if (inode->dentrys == NULL) {
        /* 第一次添加子目录项，需要为父目录分配数据块 */
        int data_blk = newfs_alloc_data_block();
        if (data_blk < 0) {
            /* 磁盘已满，分配失败 */
            return -NEWFS_ERROR_NOSPACE;
        }
        /* 数据块分配成功，继续添加目录项 */
        inode->dentrys = dentry;
    }
    else {
        dentry->brother = inode->dentrys;
        inode->dentrys = dentry;
    }
    /* 头插法 O(1) 插入，遍历时顺序为倒序插入 */
    inode->dir_cnt++;
    return inode->dir_cnt;
}

/* 分配新的Inode */
/* 分配新的Inode */
struct newfs_inode* newfs_alloc_inode(struct newfs_dentry * dentry) {
    struct newfs_inode* inode;
    int ino_idx;

    /* 扫描Inode位图寻找空闲位 */
    ino_idx = newfs_find_free_bit(newfs_super.map_inode, 
                                 NEWFS_BLKS_SZ(newfs_super.map_inode_blks));

    /* 分配失败 */
    if (ino_idx < 0 || ino_idx >= newfs_super.max_ino)
        return NULL;

    /* 分配并初始化内存Inode（使用calloc确保清零） */
    inode = (struct newfs_inode*)calloc(1, sizeof(struct newfs_inode));
    inode->ino  = ino_idx; 
    inode->size = 0;
    
    /* 建立双向关联 */
    dentry->inode = inode;
    dentry->ino   = inode->ino;
    inode->dentry = dentry;
    
    inode->dir_cnt = 0;
    inode->dentrys = NULL;
    
    /* 为普通文件预分配数据缓冲区 */
    if (NEWFS_IS_REG(inode)) {
        inode->data = (uint8_t *)calloc(1, NEWFS_BLKS_SZ(NEWFS_DATA_PER_FILE));
    }

    return inode;
}

/* 将内存Inode同步到磁盘 */
int newfs_sync_inode(struct newfs_inode * inode) {
    struct newfs_inode_d  inode_d;
    struct newfs_dentry*  dentry_cursor;
    struct newfs_dentry_d dentry_d;
    int ino             = inode->ino;
    inode_d.ino         = ino;
    inode_d.size        = inode->size;
    inode_d.ftype       = inode->dentry->ftype;
    inode_d.dir_cnt     = inode->dir_cnt;
    int offset;

    /* 写入Inode元数据 */
    if (newfs_driver_write(NEWFS_INO_OFS(ino), (uint8_t *)&inode_d, 
                     sizeof(struct newfs_inode_d)) != NEWFS_ERROR_NONE) {
        return -NEWFS_ERROR_IO;
    }

    /* 如果是目录，递归写入子目录项 */
    if (NEWFS_IS_DIR(inode)) {                       
        dentry_cursor = inode->dentrys;
        offset        = NEWFS_DATA_OFS(ino);
        while (dentry_cursor != NULL)
        {
            memcpy(dentry_d.fname, dentry_cursor->fname, NEWFS_MAX_FILE_NAME);
            dentry_d.ftype = dentry_cursor->ftype;
            dentry_d.ino = dentry_cursor->ino;
            /* 写入目录项 */
            if (newfs_driver_write(offset, (uint8_t *)&dentry_d, 
                                 sizeof(struct newfs_dentry_d)) != NEWFS_ERROR_NONE) {
                return -NEWFS_ERROR_IO;                     
            }
            
            /* 递归同步子Inode */
            if (dentry_cursor->inode != NULL) {
                newfs_sync_inode(dentry_cursor->inode);
            }

            dentry_cursor = dentry_cursor->brother;
            offset += sizeof(struct newfs_dentry_d);
        }
    }
    /* 如果是普通文件，写入数据 */
    else if (NEWFS_IS_REG(inode)) {
        if (newfs_driver_write(NEWFS_DATA_OFS(ino), inode->data, 
                             NEWFS_BLKS_SZ(NEWFS_DATA_PER_FILE)) != NEWFS_ERROR_NONE) {
            return -NEWFS_ERROR_IO;
        }
    }
    return NEWFS_ERROR_NONE;
}

/* 从磁盘读取Inode */
struct newfs_inode* newfs_read_inode(struct newfs_dentry * dentry, int ino) {
    struct newfs_inode* inode = (struct newfs_inode*)calloc(1, sizeof(struct newfs_inode));
    struct newfs_inode_d inode_d;
    struct newfs_dentry* sub_dentry;
    struct newfs_dentry_d dentry_d;
    int    dir_cnt = 0, i;

    /* 读取Inode元数据 */
    if (newfs_driver_read(NEWFS_INO_OFS(ino), (uint8_t *)&inode_d, 
                        sizeof(struct newfs_inode_d)) != NEWFS_ERROR_NONE) {
        return NULL;                    
    }
    inode->dir_cnt = 0;
    inode->ino = inode_d.ino;
    inode->size = inode_d.size;
    inode->dentry = dentry;
    inode->dentrys = NULL;

    /* 如果是目录，重建目录项链表 */
    if (NEWFS_IS_DIR(inode)) {
        dir_cnt = inode_d.dir_cnt;
        for (i = 0; i < dir_cnt; i++)
        {
            if (newfs_driver_read(NEWFS_DATA_OFS(ino) + i * sizeof(struct newfs_dentry_d), 
                                (uint8_t *)&dentry_d, 
                                sizeof(struct newfs_dentry_d)) != NEWFS_ERROR_NONE) {
                return NULL;
            }
            sub_dentry = new_dentry(dentry_d.fname, dentry_d.ftype);
            sub_dentry->parent = inode->dentry;
            sub_dentry->ino    = dentry_d.ino; 
            newfs_alloc_dentry(inode, sub_dentry);
        }
    }
    /* 如果是普通文件，读取数据 */
    else if (NEWFS_IS_REG(inode)) {
        inode->data = (uint8_t *)calloc(1, NEWFS_BLKS_SZ(NEWFS_DATA_PER_FILE));
        if (newfs_driver_read(NEWFS_DATA_OFS(ino), (uint8_t *)inode->data, 
                            NEWFS_BLKS_SZ(NEWFS_DATA_PER_FILE)) != NEWFS_ERROR_NONE) {
            return NULL;                    
        }
    }
    return inode;
}

/*
 * 辅助函数：根据索引获取目录项
 * 
 * inode: 目录 Inode
 * dir: 目标目录项的索引 (第几个子项)
 * 
 * 作用：用于 readdir 等需要按顺序遍历目录的场景。
 * 实现：遍历链表，计数直到匹配。
 */
struct newfs_dentry* newfs_get_dentry(struct newfs_inode * inode, int dir) {
    struct newfs_dentry* dentry_cursor = inode->dentrys;
    int    cnt = 0;
    while (dentry_cursor)
    {
        if (dir == cnt) {
            return dentry_cursor;
        }
        cnt++;
        dentry_cursor = dentry_cursor->brother;
    }
    return NULL;
}

/* 查找文件或目录 */
struct newfs_dentry* newfs_lookup(const char * path, boolean* is_find, boolean* is_root) {
    struct newfs_dentry* dentry_cursor = newfs_super.root_dentry;
    struct newfs_dentry* dentry_ret = NULL;
    struct newfs_inode*  inode; 
    int   total_lvl = newfs_calc_lvl(path); /* 计算路径深度 */
    int   lvl = 0;
    boolean is_hit;
    char* fname = NULL;
    char* path_cpy = (char*)calloc(1, strlen(path) + 1);
    *is_root = FALSE;
    strcpy(path_cpy, path);

    /* 特殊情况：根目录 */
    if (total_lvl == 0) {                           
        *is_find = TRUE;
        *is_root = TRUE;
        dentry_ret = newfs_super.root_dentry;
    }
    
    /* 逐层解析路径 */
    fname = strtok(path_cpy, "/");       
    while (fname)
    {   
        lvl++;
        /* 加载Inode */
        if (dentry_cursor->inode == NULL) {           
            newfs_read_inode(dentry_cursor, dentry_cursor->ino);
        }

        inode = dentry_cursor->inode;

        /* 如果中途遇到普通文件，查找失败 */
        if (NEWFS_IS_REG(inode) && lvl < total_lvl) {
            dentry_ret = inode->dentry;
            break;
        }
        
        /* 在目录中查找匹配的文件名 */
        if (NEWFS_IS_DIR(inode)) {
            dentry_cursor = inode->dentrys;
            is_hit        = FALSE;

            while (dentry_cursor)   
            {
                if (strcmp(fname, dentry_cursor->fname) == 0) {
                    is_hit = TRUE;
                    break;
                }
                dentry_cursor = dentry_cursor->brother;
            }
            
            if (!is_hit) {
                *is_find = FALSE;
                dentry_ret = inode->dentry;
                break;
            }

            if (is_hit && lvl == total_lvl) {
                *is_find = TRUE;
                dentry_ret = dentry_cursor;
                break;
            }
        }
        fname = strtok(NULL, "/");
    }

    /* 确保返回的Dentry已加载Inode */
    if (dentry_ret->inode == NULL) {
        dentry_ret->inode = newfs_read_inode(dentry_ret, dentry_ret->ino);
    }
    
    free(path_cpy);
    return dentry_ret;
}

/* 挂载文件系统 */
int newfs_mount(struct custom_options options){
    int                 ret = NEWFS_ERROR_NONE;
    int                 driver_fd;
    struct newfs_super_d  newfs_super_d; 
    struct newfs_dentry*  root_dentry;
    struct newfs_inode*   root_inode;

    int                 inode_num;
    int                 map_inode_blks;
    int                 super_blks;
    boolean             is_init = FALSE;

    newfs_super.is_mounted = FALSE;

    /* 打开驱动设备 */
    driver_fd = ddriver_open((char *)options.device);

    if (driver_fd < 0) {
        return driver_fd;
    }

    newfs_super.fd = driver_fd;
    /* 获取设备大小信息 */
    ddriver_ioctl(NEWFS_DRIVER(), IOC_REQ_DEVICE_SIZE,  &newfs_super.sz_disk);
    ddriver_ioctl(NEWFS_DRIVER(), IOC_REQ_DEVICE_IO_SZ, &newfs_super.sz_io);
    newfs_super.sz_blks = newfs_super.sz_io * 2; /* 逻辑块大小为IO大小的2倍 */
    
    root_dentry = new_dentry("/", NEWFS_DIR);     

    /* 读取超级块 */
    if (newfs_driver_read(NEWFS_SUPER_OFS, (uint8_t *)(&newfs_super_d), 
                        sizeof(struct newfs_super_d)) != NEWFS_ERROR_NONE) {
        return -NEWFS_ERROR_IO;
    }   
                                                      
    /* 检查幻数，判断是否需要格式化 */
    if (newfs_super_d.magic_num != NEWFS_MAGIC) {     
        /* 计算文件系统布局 */
        super_blks = NEWFS_ROUND_UP(sizeof(struct newfs_super_d), newfs_super.sz_blks) / newfs_super.sz_blks;

        inode_num  =  NEWFS_GET_DISK_SIZE() / ((NEWFS_DATA_PER_FILE + NEWFS_INODE_PER_FILE) * newfs_super.sz_blks);

        map_inode_blks = NEWFS_ROUND_UP(NEWFS_ROUND_UP(inode_num, UINT32_BITS), newfs_super.sz_blks) 
                         / newfs_super.sz_blks;
                                                      
        newfs_super.max_ino = (inode_num - super_blks - map_inode_blks - map_inode_blks); 
        
        /* 设置各区域偏移 */
        newfs_super_d.map_inode_offset = NEWFS_SUPER_OFS + NEWFS_BLKS_SZ(super_blks);
        newfs_super_d.map_data_offset = newfs_super_d.map_inode_offset + NEWFS_BLKS_SZ(map_inode_blks);
        newfs_super_d.data_offset = newfs_super_d.map_data_offset + NEWFS_BLKS_SZ(map_inode_blks);
        
        newfs_super_d.map_inode_blks  = map_inode_blks;
        newfs_super_d.map_data_blks   = map_inode_blks;
        newfs_super_d.sz_usage    = 0;
        newfs_super_d.max_ino     = newfs_super.max_ino;
        is_init = TRUE; /* 标记为需要初始化 */
    }
    newfs_super.sz_usage   = newfs_super_d.sz_usage;
    newfs_super.max_ino    = newfs_super_d.max_ino;      
    
    /* 分配位图内存 */
    newfs_super.map_inode = (uint8_t *)calloc(1, NEWFS_BLKS_SZ(newfs_super_d.map_inode_blks));
    newfs_super.map_inode_blks = newfs_super_d.map_inode_blks;
    newfs_super.map_inode_offset = newfs_super_d.map_inode_offset;
    
    newfs_super.map_data = (uint8_t *)calloc(1, NEWFS_BLKS_SZ(newfs_super_d.map_data_blks));
    newfs_super.map_data_blks = newfs_super_d.map_data_blks;
    newfs_super.map_data_offset = newfs_super_d.map_data_offset;
    
    newfs_super.data_offset = newfs_super_d.data_offset;

    /* 初始化或读取位图 */
    if (is_init) {
        memset(newfs_super.map_inode, 0, NEWFS_BLKS_SZ(newfs_super_d.map_inode_blks));
    } else {
        if (newfs_driver_read(newfs_super_d.map_inode_offset, (uint8_t *)(newfs_super.map_inode), 
                            NEWFS_BLKS_SZ(newfs_super_d.map_inode_blks)) != NEWFS_ERROR_NONE) {
            return -NEWFS_ERROR_IO;
        }
    }

    if (is_init) {
        memset(newfs_super.map_data, 0, NEWFS_BLKS_SZ(newfs_super_d.map_data_blks));
    } else {
        if (newfs_driver_read(newfs_super_d.map_data_offset, (uint8_t *)(newfs_super.map_data), 
                            NEWFS_BLKS_SZ(newfs_super_d.map_data_blks)) != NEWFS_ERROR_NONE) {
            return -NEWFS_ERROR_IO;
        }
    }

    /* 如果是初始化，分配根目录Inode并同步 */
    if (is_init) {                                    
        root_inode = newfs_alloc_inode(root_dentry);
        newfs_sync_inode(root_inode);
    }
    
    /* 读取根目录Inode */
    root_inode            = newfs_read_inode(root_dentry, NEWFS_ROOT_INO);  
    root_dentry->inode    = root_inode;
    newfs_super.root_dentry = root_dentry;
    newfs_super.is_mounted  = TRUE;

    return ret;
}

/******************************************************************************
*SECTION: 必做函数实现
*SECTION: FUSE操作定义
*******************************************************************************/
/* 初始化文件系统 */
void* newfs_init(struct fuse_conn_info * conn_info) {
    	/* TODO: 在这里进行挂载 */

	/* 下面是一个控制设备的示例 */
	// super.fd = ddriver_open(newfs_options.device);
	
    /* 挂载文件系统 */
    if (newfs_mount(newfs_options) != NEWFS_ERROR_NONE) {
		fuse_exit(fuse_get_context()->fuse);
		return NULL;
	} 
	return NULL;
}

/* 销毁文件系统 */
void newfs_destroy(void* p) {
    	/* TODO: 在这里进行卸载 */

    struct newfs_super_d  newfs_super_d; 

    if (!newfs_super.is_mounted) {
        return;
    }

    /* 同步根目录Inode */
    newfs_sync_inode(newfs_super.root_dentry->inode);     
                                                    
    /* 准备超级块数据 */
    newfs_super_d.magic_num           = NEWFS_MAGIC;
    newfs_super_d.map_inode_blks      = newfs_super.map_inode_blks;
    newfs_super_d.map_inode_offset    = newfs_super.map_inode_offset;
    newfs_super_d.map_data_blks       = newfs_super.map_data_blks;
    newfs_super_d.map_data_offset     = newfs_super.map_data_offset;
    newfs_super_d.data_offset         = newfs_super.data_offset;
    newfs_super_d.sz_usage            = newfs_super.sz_usage;
    newfs_super_d.max_ino             = newfs_super.max_ino;

    /* 写回超级块 */
    newfs_driver_write(NEWFS_SUPER_OFS, (uint8_t *)&newfs_super_d, 
                     sizeof(struct newfs_super_d));

    /* 写回位图 */
    newfs_driver_write(newfs_super_d.map_inode_offset, (uint8_t *)(newfs_super.map_inode), 
                         NEWFS_BLKS_SZ(newfs_super_d.map_inode_blks));

    newfs_driver_write(newfs_super_d.map_data_offset, (uint8_t *)(newfs_super.map_data), 
                         NEWFS_BLKS_SZ(newfs_super_d.map_data_blks));

    /* 清理资源 */
    free(newfs_super.map_inode);
    free(newfs_super.map_data);
    ddriver_close(newfs_super.fd);
}

/* 创建目录 */
int newfs_mkdir(const char* path, mode_t mode) {
    	/* TODO: 解析路径，创建目录 */
	// return 0;

    (void)mode;
	boolean is_find, is_root;
	char* fname;
    /* 检查路径是否存在 */
	struct newfs_dentry* last_dentry = newfs_lookup(path, &is_find, &is_root);
	struct newfs_dentry* dentry;
	struct newfs_inode*  inode;

    /* 如果已存在，返回错误 */
	if (is_find) {
		return -NEWFS_ERROR_EXISTS;
	}

    /* 检查父节点类型 */
	if (NEWFS_IS_REG(last_dentry->inode)) {
		return -NEWFS_ERROR_UNSUPPORTED;
	}

    /* 获取目录名 */
	fname  = newfs_get_fname(path);
    
    /* 创建新目录项和Inode */
	dentry = new_dentry(fname, NEWFS_DIR); 
	dentry->parent = last_dentry;
	inode  = newfs_alloc_inode(dentry);
	newfs_alloc_dentry(last_dentry->inode, dentry);
	
	return NEWFS_ERROR_NONE;
}

/* 获取文件属性 */
int newfs_getattr(const char* path, struct stat * newfs_stat) {
		/* TODO: 解析路径，获取Inode，填充newfs_stat，可参考/fs/simplefs/sfs.c的sfs_getattr()函数实现 */
    boolean	is_find, is_root;
    /* 查找文件 */
	struct newfs_dentry* dentry = newfs_lookup(path, &is_find, &is_root);
	if (is_find == FALSE) {
		return -NEWFS_ERROR_NOTFOUND;
	}

    /* 根据Inode类型设置st_mode */
	if (NEWFS_IS_DIR(dentry->inode)) {
		newfs_stat->st_mode = S_IFDIR | NEWFS_DEFAULT_PERM;
		newfs_stat->st_size = dentry->inode->dir_cnt * sizeof(struct newfs_dentry_d);
	}
	else if (NEWFS_IS_REG(dentry->inode)) {
		newfs_stat->st_mode = S_IFREG | NEWFS_DEFAULT_PERM;
		newfs_stat->st_size = dentry->inode->size;
	}

    /* 设置其他属性 */
	newfs_stat->st_nlink = 1;
	newfs_stat->st_uid 	 = getuid();
	newfs_stat->st_gid 	 = getgid();
	newfs_stat->st_atime   = time(NULL);
	newfs_stat->st_mtime   = time(NULL);
	newfs_stat->st_blksize = NEWFS_GET_IO_SIZE();

    /* 根目录特殊处理 */
	if (is_root) {
		newfs_stat->st_size	= newfs_super.sz_usage; 
		newfs_stat->st_blocks = NEWFS_GET_DISK_SIZE() / NEWFS_GET_IO_SIZE();
		newfs_stat->st_nlink  = 2;		
	}
	return NEWFS_ERROR_NONE;
}

/* 读取目录内容 */
int newfs_readdir(const char * path, void * buf, fuse_fill_dir_t filler, off_t offset,
 			    		 struct fuse_file_info * fi) {

        /* TODO: 解析路径，获取目录的Inode，并读取目录项，利用filler填充到buf，可参考/fs/simplefs/sfs.c的sfs_readdir()函数实现 */                        
    boolean	is_find, is_root;
	int		cur_dir = offset;

    /* 查找目录 */
	struct newfs_dentry* dentry = newfs_lookup(path, &is_find, &is_root);
	struct newfs_dentry* sub_dentry;
	struct newfs_inode* inode;
	if (is_find) {
		inode = dentry->inode;
        /* 获取指定偏移的子目录项 */
		sub_dentry = newfs_get_dentry(inode, cur_dir);
		if (sub_dentry) {
            /* 填充缓冲区 */
			filler(buf, sub_dentry->fname, NULL, ++offset);
		}
		return NEWFS_ERROR_NONE;
	}
	return -NEWFS_ERROR_NOTFOUND;
}

/* 创建节点（文件或目录） */
int newfs_mknod(const char* path, mode_t mode, dev_t dev) {
		/* TODO: 解析路径，并创建相应的文件 */
    
    
    boolean	is_find, is_root;
	
    /* 查找路径是否存在 */
	struct newfs_dentry* last_dentry = newfs_lookup(path, &is_find, &is_root);
	struct newfs_dentry* dentry;
	struct newfs_inode* inode;
	char* fname;
	
    /* 如果已存在，返回错误 */
	if (is_find == TRUE) {
		return -NEWFS_ERROR_EXISTS;
	}

	fname = newfs_get_fname(path);
	
    /* 根据mode创建不同类型的dentry */
	if (S_ISREG(mode)) {
		dentry = new_dentry(fname, NEWFS_REG_FILE);
	}
	else if (S_ISDIR(mode)) {
		dentry = new_dentry(fname, NEWFS_DIR);
	}
	else {
		dentry = new_dentry(fname, NEWFS_REG_FILE);
	}
	dentry->parent = last_dentry;
    
    /* 分配Inode并链接 */
	inode = newfs_alloc_inode(dentry);
	newfs_alloc_dentry(last_dentry->inode, dentry);

	return NEWFS_ERROR_NONE;
}

/*
 * 修改文件时间 (FUSE Hook: utimens)
 * 
 * 当用户执行 touch 或其他修改文件时间的操作时调用。
 * 本实验简化处理，暂未实现具体逻辑。
 */
int newfs_utimens(const char* path, const struct timespec tv[2]) {
	(void)path;
	return 0;
}

/* FUSE 回调表：将各文件系统操作绑定到 newfs 的实现 */
static struct fuse_operations operations = {
	.init = newfs_init,						 
	.destroy = newfs_destroy,				 
	.mkdir = newfs_mkdir,					 
	.getattr = newfs_getattr,				 
	.readdir = newfs_readdir,				 
	.mknod = newfs_mknod,					 
	.utimens = newfs_utimens,				 
};

int main(int argc, char **argv)
{
    int ret;
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);

	/* 默认设备路径可被命令行 --device 覆盖 */
	newfs_options.device = strdup("/root/ddriver");

	if (fuse_opt_parse(&args, &newfs_options, option_spec, NULL) == -1)
		return -1;
	
	/* fuse_main 进入事件循环，直到卸载或进程终止 */
	ret = fuse_main(args.argc, args.argv, &operations, NULL);
	fuse_opt_free_args(&args);
	return ret;
}
