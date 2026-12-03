#ifndef RISKOS_SYSCALL_ABI_H
#define RISKOS_SYSCALL_ABI_H

#include <stdint.h>

#define RKEX_MAGIC 0x58454B52U /* "RKEX" little-endian */
#define RKRD_MAGIC 0x44524B52U /* "RKRD" little-endian */

#define USER_ARENA_BASE 0x00030000U
#define USER_ARENA_SIZE 0x0000E000U /* 56 KB */
#define USER_STACK_TOP  0x0003DFF0U

struct rkex_header {
  uint32_t magic;
  uint32_t entry;
  uint32_t image_size;
  uint32_t bss_size;
  uint32_t flags;
  uint32_t reserved;
};

/* Open flags */
#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR   0x0002
#define O_CREAT  0x0040
#define O_TRUNC  0x0200
#define O_APPEND 0x0400

/* File types */
#define RK_TYPE_FILE 1
#define RK_TYPE_DIR  2

struct rk_stat {
  uint32_t type;
  uint32_t size;
  uint32_t blocks;
  uint32_t inode;
};

struct rk_dirent {
  char name[32];
  uint32_t type;
  uint32_t size;
  uint32_t inode;
};

struct rk_sysinfo {
  uint32_t uptime_ms;
  uint32_t ramfs_total_bytes;
  uint32_t ramfs_used_bytes;
  uint32_t ramfs_inodes_used;
  uint32_t ramfs_inodes_total;
  uint32_t user_arena_bytes;
};

/* Syscall numbers (a7) */
#define SYS_EXIT        0
#define SYS_WRITE       1
#define SYS_READ        2
#define SYS_OPEN        3
#define SYS_CLOSE       4
#define SYS_STAT        5
#define SYS_READDIR     6
#define SYS_MKDIR       7
#define SYS_UNLINK      8
#define SYS_TIME_US     9
#define SYS_GETC_NB     10
#define SYS_VGA_ACQUIRE 11
#define SYS_VGA_PRESENT 12
#define SYS_VGA_RELEASE 13
#define SYS_SYSINFO     14
#define SYS_GETCWD      15
#define SYS_SETCOLOR    16

#endif /* RISKOS_SYSCALL_ABI_H */
