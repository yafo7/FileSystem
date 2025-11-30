/* main.c源码 - 用户空间文件系统示例程序
 *
 * 本程序实现了一个简化的用户空间文件系统（User-Space Filesystem），
 * 使用FUSE（Filesystem in Userspace）框架在用户空间实现文件系统功能。
 *
 * FUSE允许用户程序在不修改内核代码的情况下实现自己的文件系统。
 * 当用户访问挂载点时，内核FUSE模块会将请求转发给用户空间的程序处理。
 */
#define _XOPEN_SOURCE 700          /* 启用POSIX.1-2004扩展功能，包括某些系统调用 */

#define FUSE_USE_VERSION 26        /* 指定FUSE API版本26，兼容性较好 */

/* 系统头文件包含 */
#include "stdio.h"                 /* 标准输入输出函数：printf、sprintf等 */
#include "fuse.h"                  /* FUSE框架核心头文件，包含文件系统操作结构体定义 */
#include "../include/ddriver.h"    /* 自定义磁盘驱动接口头文件 */
#include <linux/fs.h>              /* Linux文件系统相关定义 */
#include "pwd.h"                   /* 用户密码数据库相关函数，用于获取用户主目录 */
#include "unistd.h"                /* UNIX标准函数：getuid、系统调用等 */
#include "string.h"                /* 字符串处理函数：strcmp、strcpy、memcpy等 */
#include <stdlib.h>                /* 标准库函数：malloc、free、exit等 */

/*
 * 默认文件权限定义
 * 0777表示所有用户（文件所有者、组用户、其他用户）都有读、写、执行权限
 * 八进制表示：0777 = 0b111 111 111，每一位代表一种权限
 */
#define DEMO_DEFAULT_PERM        0777


/*
 * 超级块结构体 - 文件系统的元数据信息
 *
 * 超级块是文件系统的核心数据结构，存储了文件系统的全局信息。
 * 在真实文件系统中，超级块通常存储在磁盘的固定位置（如第一个扇区），
 * 文件系统挂载时会被读取到内存中。
 */
struct demo_super
{
    int     driver_fd;  /* 模拟磁盘的文件描述符，用于后续的磁盘读写操作 */

    int     sz_io;      /* 磁盘最小I/O单位大小，单位：字节。通常是扇区大小（如512字节） */
    int     sz_disk;    /* 磁盘总容量大小，单位：字节 */
    int     sz_blks;    /* 文件系统逻辑块大小，单位：字节 */
};

/*
 * 目录项结构体 - 表示目录中的一个文件或子目录
 *
 * 目录项是目录文件的基本组成单位，包含了文件的基本标识信息。
 * 在真实文件系统中，目录项还包含inode编号、文件类型、长度等信息。
 */
struct demo_dentry
{
    char    fname[128]; /* 文件名，最大支持127个字符（+1个字符串结束符'\0'） */
};

/* 全局超级块实例，存储当前文件系统的运行时信息 */
struct demo_super super;

/* 设备名称常量，用于构建模拟磁盘设备的完整路径 */
#define DEVICE_NAME "ddriver"

/*
 * 挂载文件系统 - FUSE文件系统初始化函数
 *
 * 这是FUSE框架调用的第一个钩子函数，在文件系统被挂载时执行。
 * 主要职责包括：
 * 1. 打开模拟磁盘设备
 * 2. 获取设备物理参数
 * 3. 初始化文件系统超级块
 *
 * @param conn_info: FUSE连接信息，包含连接相关参数
 * @return: 返回用户数据指针，将传递给其他FUSE函数
 */
static void* demo_mount(struct fuse_conn_info * conn_info){
    /* 步骤1：构建设备路径并打开模拟磁盘驱动 */
    char device_path[128] = {0};                                     /* 设备路径缓冲区 */
    sprintf(device_path, "%s/" DEVICE_NAME, getpwuid(getuid())->pw_dir);/* 构建完整路径：用户主目录/设备名 */
    super.driver_fd = ddriver_open(device_path);                     /* 打开设备，获得文件描述符 */

    printf("super.driver_fd: %d\n", super.driver_fd);                /* 调试输出：打印文件描述符 */

    //change1 获取设备物理属性并填充超级块信息
    /*
     * 步骤2：获取设备物理属性并填充超级块信息
     *
     * 文件系统需要了解底层存储设备的物理特性才能正确进行I/O操作。
     * 使用ddriver_ioctl系统调用获取设备参数：
     * - IOC_REQ_DEVICE_IO_SZ: 获取设备I/O大小（扇区大小）
     * - IOC_REQ_DEVICE_SIZE: 获取设备总容量
     * 逻辑块大小设置为I/O大小的2倍（1024字节）
     */
    ddriver_ioctl(super.driver_fd, IOC_REQ_DEVICE_IO_SZ, &super.sz_io); /* 获取驱动的IO大小（扇区大小） */
    ddriver_ioctl(super.driver_fd, IOC_REQ_DEVICE_SIZE, &super.sz_disk); /* 获取驱动的总大小 */
    super.sz_blks = super.sz_io * 2; /* 设置逻辑块大小为IO大小的2倍（1024字节） */

    return 0;        /* 返回空指针作为用户数据 */
}

/*
 * 卸载文件系统 - FUSE文件系统清理函数
 *
 * 这是FUSE框架在文件系统被卸载时调用的钩子函数。
 * 主要职责是释放文件系统挂载时分配的资源，确保系统资源不泄漏。
 *
 * @param p: 在mount时返回的用户数据指针
 */
static void demo_umount(void* p){
    /* 关闭模拟磁盘驱动，释放文件描述符 */
    ddriver_close(super.driver_fd);
}

/*
 * 遍历目录 - FUSE目录读取钩子函数
 *
 * 当用户执行ls命令时，FUSE框架会调用此函数来获取目录内容。
 * 该函数负责从磁盘读取目录项信息并返回给用户。
 *
 * @param path: 要读取的目录路径（在本实验中只有根目录"/"）
 * @param buf: FUSE提供的缓冲区，用于存储目录项信息
 * @param filler: FUSE提供的回调函数，用于将目录项添加到缓冲区
 * @param offset: 读取偏移量（用于分页读取）
 * @param fi: 文件信息结构体（包含文件句柄等）
 * @return: 成功返回0，失败返回负数错误码
 */
static int demo_readdir(const char* path, void* buf, fuse_fill_dir_t filler, off_t offset, struct fuse_file_info* fi)
{
    /* 实验提示：任务一中学生无需关注传入参数的具体含义，也不要直接使用上述参数 */

    char filename[128]; /* 文件名缓冲区，用于存储从磁盘读取的文件名 */

    //change2 从磁盘第500个逻辑块读取目录项
    /*
     * 根据题目要求，从磁盘第500个逻辑块读取目录项。
     * 逻辑块大小已在mount中设置为2倍IO大小（即1024字节）。
     */
    off_t off = 500 * super.sz_blks;

    //change3 移动磁盘读写头到指定位置
    /* 移动磁盘读写头 */
    ddriver_seek(super.driver_fd, off, SEEK_SET);

    //change4 分配缓冲区并读取一个块
    /* 分配缓冲区并读取一个块 */
    char *block_buf = (char *)malloc(super.sz_io);
    ddriver_read(super.driver_fd, block_buf, super.sz_io);

    //change5 解析目录项数据
    /* 解析目录项数据 */
    struct demo_dentry dentry;
    memcpy(&dentry, block_buf, sizeof(struct demo_dentry));

    //change6 填充文件名
    /* 填充文件名 */
    strcpy(filename, dentry.fname);

    //change7 释放缓冲区
    /* 释放缓冲区 */
    free(block_buf);

    /*
     * 使用FUSE提供的filler函数将文件名添加到目录项列表中
     * filler是FUSE框架提供的回调函数，负责将目录项信息正确地传递给内核
     * 参数说明：
     * - buf: FUSE提供的缓冲区
     * - filename: 要添加的文件名
     * - NULL: 文件状态信息（本实验中不需要）
     * - 0: 偏移量（本实验中不使用）
     */
    return filler(buf, filename, NULL, 0);
}

/*
 * 获取文件属性 - FUSE文件属性钩子函数
 *
 * 当用户执行ls -l命令或访问文件属性时，FUSE框架会调用此函数。
 * 该函数负责设置文件的元数据信息，如文件类型、权限、大小等。
 *
 * @param path: 文件路径，在本实验中只有"/"（根目录）和其他文件两种情况
 * @param stbuf: 文件状态结构体指针，用于填充文件属性信息
 * @return: 成功返回0，失败返回负数错误码
 */
static int demo_getattr(const char* path, struct stat *stbuf)
{
    //change8 完善文件属性设置
    /* 设置文件属性 */
    if(strcmp(path, "/") == 0) {
        stbuf->st_mode = DEMO_DEFAULT_PERM | S_IFDIR;
        stbuf->st_nlink = 2;
    } else {
        stbuf->st_mode = S_IFREG | DEMO_DEFAULT_PERM;
        stbuf->st_nlink = 1;
        stbuf->st_size = 0; // 简化处理，大小为0
    }
    stbuf->st_uid = getuid();
    stbuf->st_gid = getgid();
    stbuf->st_atime = time(NULL);
    stbuf->st_mtime = time(NULL);

    return 0;
}

/*
 * FUSE文件系统操作结构体 - 定义文件系统的所有钩子函数
 *注册文件系统接口
 * 根据任务1要求，只需要实现前四个核心钩子函数即可完成基本的ls操作：
 * 1. init: 文件系统挂载时调用，负责初始化资源
 * 2. destroy: 文件系统卸载时调用，负责清理资源
 * 3. getattr: 获取文件属性，ls命令依赖
 * 4. readdir: 读取目录内容，ls命令依赖
 */
static struct fuse_operations ops = {
	.init = demo_mount,						          /* mount文件系统：初始化超级块和设备 */
	.destroy = demo_umount,							  /* umount文件系统：释放资源 */
	.getattr = demo_getattr,							  /* 获取文件属性：设置文件类型和权限 */
	.readdir = demo_readdir,							  /* 填充目录项：从磁盘读取文件名 */
};

/*
 * 程序主函数 - FUSE文件系统入口点
 *
 * 该函数负责：
 * 1. 解析命令行参数（如挂载点、调试选项等）
 * 2. 初始化FUSE框架
 * 3. 注册文件系统操作函数
 * 4. 启动事件循环，处理文件系统请求
 *
 * @param argc: 命令行参数数量
 * @param argv: 命令行参数数组
 * @return: 程序退出状态码，0表示成功
 */
int main(int argc, char *argv[])
{
    int ret = 0;                                                    /* 程序返回值 */
    struct fuse_args args = FUSE_ARGS_INIT(argc, argv);            /* 初始化FUSE参数结构体 */

    /* 启动FUSE主循环，开始处理文件系统请求 */
    ret = fuse_main(args.argc, args.argv, &ops, NULL);

    /* 释放FUSE参数结构体占用的内存 */
    fuse_opt_free_args(&args);

    return ret;                                                    /* 返回程序退出状态 */
}
