#ifndef _TYPES_H_
#define _TYPES_H_

#include <stdint.h>

/******************************************************************************
* SECTION: Type def
*******************************************************************************/
typedef int          boolean;
typedef uint16_t     flag16;

typedef enum newfs_file_type {
    NEWFS_REG_FILE,
    NEWFS_DIR,
    NEWFS_SYM_LINK
} NEWFS_FILE_TYPE;

/******************************************************************************
* SECTION: Macro
*******************************************************************************/
#define TRUE                    1
#define FALSE                   0
#define UINT32_BITS             32
#define UINT8_BITS              8

//new-change1 定义文件系统魔数和常量
#define NEWFS_MAGIC             0x52415453  
#define NEWFS_SUPER_OFS         0
#define NEWFS_ROOT_INO          0

//new-change2 定义错误码
#define NEWFS_ERROR_NONE          0
#define NEWFS_ERROR_ACCESS        EACCES
#define NEWFS_ERROR_SEEK          ESPIPE     
#define NEWFS_ERROR_ISDIR         EISDIR
#define NEWFS_ERROR_NOSPACE       ENOSPC
#define NEWFS_ERROR_EXISTS        EEXIST
#define NEWFS_ERROR_NOTFOUND      ENOENT
#define NEWFS_ERROR_UNSUPPORTED   ENXIO
#define NEWFS_ERROR_IO            EIO     
#define NEWFS_ERROR_INVAL         EINVAL 

//new-change3 定义文件系统参数
#define NEWFS_MAX_FILE_NAME       128
#define NEWFS_INODE_PER_FILE      1
#define NEWFS_DATA_PER_FILE       16
#define NEWFS_DEFAULT_PERM        0777

//new-change4 定义对齐和计算宏
#define NEWFS_ROUND_DOWN(value, round)    ((value) % (round) == 0 ? (value) : ((value) / (round)) * (round))
#define NEWFS_ROUND_UP(value, round)      ((value) % (round) == 0 ? (value) : ((value) / (round) + 1) * (round))

#define NEWFS_BLKS_SZ(blks)               ((blks) * newfs_super.sz_blks)
#define NEWFS_ASSIGN_FNAME(pnewfs_dentry, _fname) \
                                        memcpy(pnewfs_dentry->fname, _fname, strlen(_fname))

/******************************************************************************
* SECTION: FS Specific Structure - In memory structure
*******************************************************************************/
struct newfs_dentry;
struct newfs_inode;
struct newfs_super;

struct custom_options {
	const char*        device;
};

//new-change5 定义内存中的超级块结构
/* 内存中的超级块结构 */
struct newfs_super {
    uint32_t magic;         /* 幻数 */
    int      fd;            /* 驱动文件描述符 */
    
    int      sz_io;         /* IO大小（扇区大小） */
    int      sz_blks;       /* 逻辑块大小 */
    int      sz_disk;       /* 磁盘总大小 */
    int      sz_usage;      /* 已用空间 */
    
    int      max_ino;       /* 最大Inode数 */
    
    /* 位图管理 */
    uint8_t* map_inode;     /* Inode位图 */
    int      map_inode_blks;   /* Inode位图占用块数 */
    int      map_inode_offset; /* Inode位图磁盘偏移 */
    
    uint8_t* map_data;      /* 数据位图 */
    int      map_data_blks;    /* 数据位图占用块数 */
    int      map_data_offset;  /* 数据位图磁盘偏移 */

    int      data_offset;   /* 数据区起始偏移 */

    boolean  is_mounted;    /* 挂载标志 */

    struct newfs_dentry* root_dentry; /* 根目录项 */
};

//new-change6 定义内存中的索引节点结构
/* 内存中的索引节点结构 */
struct newfs_inode {
    int                ino;             /* Inode编号 */
    int                size;            /* 文件大小 */
    int                dir_cnt;         /* 目录项数量 */
    
    /* 内存辅助指针 */
    struct newfs_dentry* dentry;        /* 反向指针 */
    struct newfs_dentry* dentrys;       /* 子目录项链表头 */
    
    uint8_t*           data;            /* 数据缓冲区 */
};

//new-change7 定义内存中的目录项结构
/* 内存中的目录项结构 */
struct newfs_dentry {
    char               fname[NEWFS_MAX_FILE_NAME]; /* 文件名 */
    
    /* 树状结构指针 */
    struct newfs_dentry* parent;                   /* 父目录 */
    struct newfs_dentry* brother;                  /* 兄弟节点 */
    
    int                ino;                        /* Inode编号 */
    struct newfs_inode*  inode;                    /* Inode指针 */
    NEWFS_FILE_TYPE      ftype;                    /* 文件类型 */
};

/******************************************************************************
* SECTION: FS Specific Structure - Disk structure
*******************************************************************************/
//new-change8 定义磁盘上的超级块结构
struct newfs_super_d
{
    uint32_t           magic_num;        /* 幻数 */
    uint32_t           sz_usage;         /* 已使用空间 */
    
    uint32_t           max_ino;          /* 最大Inode数 */
    uint32_t           map_inode_blks;   /* Inode位图块数 */
    uint32_t           map_inode_offset; /* Inode位图偏移 */
    uint32_t           map_data_blks;    /* 数据位图块数 */
    uint32_t           map_data_offset;  /* 数据位图偏移 */
    uint32_t           data_offset;      /* 数据区偏移 */
};

//new-change9 定义磁盘上的索引节点结构
struct newfs_inode_d
{
    uint32_t           ino;              /* Inode编号 */
    uint32_t           size;             /* 文件大小 */
    uint32_t           dir_cnt;          /* 目录项数量 */
    NEWFS_FILE_TYPE    ftype;            /* 文件类型 */
};  

//new-change10 定义磁盘上的目录项结构
struct newfs_dentry_d
{
    char               fname[NEWFS_MAX_FILE_NAME]; /* 文件名 */
    NEWFS_FILE_TYPE    ftype;                      /* 文件类型 */
    uint32_t           ino;                        /* Inode编号 */
};  

#endif /* _TYPES_H_ */
