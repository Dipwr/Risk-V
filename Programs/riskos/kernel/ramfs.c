#include "kernel.h"

#define RAMFS_MAX_INODES 64
#define RAMFS_MAX_BLOCKS 384
#define RAMFS_BLK_SIZE   256U
#define RAMFS_MAX_FDS    12

#define BLK_FREE 0xFFFEU
#define BLK_EOF  0xFFFFU

struct ramfs_inode {
  uint8_t used;
  uint8_t type;
  uint16_t first_block;
  uint32_t size;
  uint32_t blocks;
  uint16_t parent_inode;
};

struct dir_slot {
  uint16_t inode;
  char name[30];
};

struct ramfs_fd {
  uint8_t used;
  uint16_t inode;
  int flags;
  uint32_t offset;
};

static struct ramfs_inode s_inodes[RAMFS_MAX_INODES];
static uint16_t s_block_next[RAMFS_MAX_BLOCKS];
static uint8_t s_pool[RAMFS_MAX_BLOCKS][RAMFS_BLK_SIZE];
static struct ramfs_fd s_fds[RAMFS_MAX_FDS];

static uint16_t s_cwd_inode = 0;
static char s_cwd_path[128] = "/";
static uint32_t s_used_blocks = 0;
static uint32_t s_used_inodes = 0;

static int alloc_block(void) {
  for (int i = 0; i < RAMFS_MAX_BLOCKS; i++) {
    if (s_block_next[i] == BLK_FREE) {
      s_block_next[i] = BLK_EOF;
      k_memset(s_pool[i], 0, RAMFS_BLK_SIZE);
      s_used_blocks++;
      return i;
    }
  }
  return -1;
}

static void free_chain(uint16_t blk) {
  while (blk != BLK_EOF && blk < RAMFS_MAX_BLOCKS) {
    uint16_t next = s_block_next[blk];
    s_block_next[blk] = BLK_FREE;
    if (s_used_blocks > 0) s_used_blocks--;
    blk = next;
  }
}

static int alloc_inode(uint8_t type, uint16_t parent) {
  for (int i = 0; i < RAMFS_MAX_INODES; i++) {
    if (!s_inodes[i].used) {
      s_inodes[i].used = 1;
      s_inodes[i].type = type;
      s_inodes[i].first_block = BLK_EOF;
      s_inodes[i].size = 0;
      s_inodes[i].blocks = 0;
      s_inodes[i].parent_inode = parent;
      s_used_inodes++;
      return i;
    }
  }
  return -1;
}

static void free_inode(uint16_t ino) {
  if (ino == 0 || ino >= RAMFS_MAX_INODES || !s_inodes[ino].used) return;
  free_chain(s_inodes[ino].first_block);
  s_inodes[ino].used = 0;
  if (s_used_inodes > 0) s_used_inodes--;
}

static int inode_read_at(uint16_t ino, uint32_t offset, void *buf, uint32_t len) {
  struct ramfs_inode *node = &s_inodes[ino];
  if (offset >= node->size) return 0;
  if (offset + len > node->size) len = node->size - offset;

  uint32_t blk_idx = offset / RAMFS_BLK_SIZE;
  uint32_t blk_off = offset % RAMFS_BLK_SIZE;
  uint16_t cur = node->first_block;
  while (blk_idx > 0 && cur != BLK_EOF) {
    cur = s_block_next[cur];
    blk_idx--;
  }

  uint8_t *out = (uint8_t *)buf;
  uint32_t done = 0;
  while (done < len && cur != BLK_EOF) {
    uint32_t chunk = RAMFS_BLK_SIZE - blk_off;
    if (chunk > len - done) chunk = len - done;
    k_memcpy(out + done, &s_pool[cur][blk_off], chunk);
    done += chunk;
    blk_off = 0;
    cur = s_block_next[cur];
  }
  return (int)done;
}

static int inode_write_at(uint16_t ino, uint32_t offset, const void *buf, uint32_t len) {
  struct ramfs_inode *node = &s_inodes[ino];
  if (len == 0) return 0;

  uint32_t target_end = offset + len;
  uint32_t needed_blocks = (target_end + RAMFS_BLK_SIZE - 1U) / RAMFS_BLK_SIZE;

  if (node->first_block == BLK_EOF && needed_blocks > 0) {
    int b = alloc_block();
    if (b < 0) return -1;
    node->first_block = (uint16_t)b;
    node->blocks = 1;
  }

  uint16_t cur = node->first_block;
  uint32_t count = 1;
  while (count < needed_blocks) {
    if (s_block_next[cur] == BLK_EOF) {
      int nb = alloc_block();
      if (nb < 0) return -1;
      s_block_next[cur] = (uint16_t)nb;
      node->blocks++;
    }
    cur = s_block_next[cur];
    count++;
  }

  uint32_t blk_idx = offset / RAMFS_BLK_SIZE;
  uint32_t blk_off = offset % RAMFS_BLK_SIZE;
  cur = node->first_block;
  while (blk_idx > 0 && cur != BLK_EOF) {
    cur = s_block_next[cur];
    blk_idx--;
  }

  const uint8_t *in = (const uint8_t *)buf;
  uint32_t done = 0;
  while (done < len && cur != BLK_EOF) {
    uint32_t chunk = RAMFS_BLK_SIZE - blk_off;
    if (chunk > len - done) chunk = len - done;
    k_memcpy(&s_pool[cur][blk_off], in + done, chunk);
    done += chunk;
    blk_off = 0;
    cur = s_block_next[cur];
  }

  if (target_end > node->size) node->size = target_end;
  return (int)done;
}

int ramfs_resolve_path(const char *in_path, char *out_path, size_t out_sz) {
  if (!in_path || !in_path[0] || out_sz < 2) return -1;

  char tmp[128];
  if (in_path[0] == '/') {
    k_strncpy(tmp, in_path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
  } else {
    k_strncpy(tmp, s_cwd_path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    size_t l = k_strlen(tmp);
    if (l > 1 && l < sizeof(tmp) - 1) {
      tmp[l++] = '/';
      tmp[l] = '\0';
    }
    k_strncpy(tmp + l, in_path, sizeof(tmp) - 1 - l);
    tmp[sizeof(tmp) - 1] = '\0';
  }

  char segs[16][30];
  int depth = 0;
  const char *p = tmp;
  while (*p) {
    while (*p == '/') p++;
    if (!*p) break;
    char seg[30];
    int n = 0;
    while (*p && *p != '/') {
      if (n < 29) seg[n++] = *p;
      p++;
    }
    seg[n] = '\0';
    if (k_strcmp(seg, ".") == 0) {
      continue;
    } else if (k_strcmp(seg, "..") == 0) {
      if (depth > 0) depth--;
    } else if (depth < 16) {
      k_strcpy(segs[depth++], seg);
    }
  }

  size_t pos = 0;
  if (depth == 0) {
    out_path[0] = '/';
    out_path[1] = '\0';
    return 0;
  }
  for (int i = 0; i < depth; i++) {
    if (pos + 1 + k_strlen(segs[i]) + 1 > out_sz) return -1;
    out_path[pos++] = '/';
    k_strcpy(out_path + pos, segs[i]);
    pos += k_strlen(segs[i]);
  }
  out_path[pos] = '\0';
  return 0;
}

static int dir_find(uint16_t dir_ino, const char *name) {
  if (!s_inodes[dir_ino].used || s_inodes[dir_ino].type != RK_TYPE_DIR) return -1;
  uint32_t total = s_inodes[dir_ino].size;
  struct dir_slot slot;
  for (uint32_t off = 0; off + sizeof(slot) <= total; off += sizeof(slot)) {
    if (inode_read_at(dir_ino, off, &slot, sizeof(slot)) == (int)sizeof(slot)) {
      if (slot.inode != 0 && k_strcmp(slot.name, name) == 0) {
        return (int)slot.inode;
      }
    }
  }
  return -1;
}

static int dir_add(uint16_t dir_ino, const char *name, uint16_t child_ino) {
  uint32_t total = s_inodes[dir_ino].size;
  struct dir_slot slot;
  for (uint32_t off = 0; off + sizeof(slot) <= total; off += sizeof(slot)) {
    if (inode_read_at(dir_ino, off, &slot, sizeof(slot)) == (int)sizeof(slot)) {
      if (slot.inode == 0) {
        slot.inode = child_ino;
        k_memset(slot.name, 0, sizeof(slot.name));
        k_strncpy(slot.name, name, sizeof(slot.name) - 1);
        return inode_write_at(dir_ino, off, &slot, sizeof(slot)) == (int)sizeof(slot) ? 0 : -1;
      }
    }
  }
  slot.inode = child_ino;
  k_memset(slot.name, 0, sizeof(slot.name));
  k_strncpy(slot.name, name, sizeof(slot.name) - 1);
  return inode_write_at(dir_ino, total, &slot, sizeof(slot)) == (int)sizeof(slot) ? 0 : -1;
}

static int dir_remove(uint16_t dir_ino, const char *name) {
  uint32_t total = s_inodes[dir_ino].size;
  struct dir_slot slot;
  for (uint32_t off = 0; off + sizeof(slot) <= total; off += sizeof(slot)) {
    if (inode_read_at(dir_ino, off, &slot, sizeof(slot)) == (int)sizeof(slot)) {
      if (slot.inode != 0 && k_strcmp(slot.name, name) == 0) {
        slot.inode = 0;
        slot.name[0] = '\0';
        return inode_write_at(dir_ino, off, &slot, sizeof(slot)) == (int)sizeof(slot) ? 0 : -1;
      }
    }
  }
  return -1;
}

static int dir_is_empty(uint16_t dir_ino) {
  uint32_t total = s_inodes[dir_ino].size;
  struct dir_slot slot;
  for (uint32_t off = 0; off + sizeof(slot) <= total; off += sizeof(slot)) {
    if (inode_read_at(dir_ino, off, &slot, sizeof(slot)) == (int)sizeof(slot)) {
      if (slot.inode != 0) return 0;
    }
  }
  return 1;
}

static int lookup_path(const char *path, int *parent_out, char *leaf_out) {
  char norm[128];
  if (ramfs_resolve_path(path, norm, sizeof(norm)) < 0) return -1;
  if (k_strcmp(norm, "/") == 0) {
    if (parent_out) *parent_out = 0;
    if (leaf_out) leaf_out[0] = '\0';
    return 0;
  }

  uint16_t cur = 0;
  const char *p = norm + 1;
  while (*p) {
    char seg[30];
    int n = 0;
    while (*p && *p != '/') {
      if (n < 29) seg[n++] = *p;
      p++;
    }
    seg[n] = '\0';
    if (*p == '/') {
      p++;
      int nxt = dir_find(cur, seg);
      if (nxt < 0 || s_inodes[nxt].type != RK_TYPE_DIR) return -1;
      cur = (uint16_t)nxt;
    } else {
      if (parent_out) *parent_out = (int)cur;
      if (leaf_out) k_strcpy(leaf_out, seg);
      return dir_find(cur, seg);
    }
  }
  return -1;
}

void ramfs_init(void) {
  k_memset(s_inodes, 0, sizeof(s_inodes));
  k_memset(s_fds, 0, sizeof(s_fds));
  for (int i = 0; i < RAMFS_MAX_BLOCKS; i++) s_block_next[i] = BLK_FREE;
  s_used_blocks = 0;
  s_used_inodes = 0;
  alloc_inode(RK_TYPE_DIR, 0); /* inode 0 = '/' */
  s_cwd_inode = 0;
  k_strcpy(s_cwd_path, "/");
}

int ramfs_mkdir(const char *path) {
  int parent = -1;
  char name[30];
  int existing = lookup_path(path, &parent, name);
  if (existing >= 0 || parent < 0 || name[0] == '\0') return -1;

  int ino = alloc_inode(RK_TYPE_DIR, (uint16_t)parent);
  if (ino < 0) return -1;
  if (dir_add((uint16_t)parent, name, (uint16_t)ino) < 0) {
    free_inode((uint16_t)ino);
    return -1;
  }
  return 0;
}

int ramfs_open(const char *path, int flags) {
  int parent = -1;
  char name[30];
  int ino = lookup_path(path, &parent, name);

  if (ino < 0) {
    if (!(flags & O_CREAT) || parent < 0 || name[0] == '\0') return -1;
    ino = alloc_inode(RK_TYPE_FILE, (uint16_t)parent);
    if (ino < 0) return -1;
    if (dir_add((uint16_t)parent, name, (uint16_t)ino) < 0) {
      free_inode((uint16_t)ino);
      return -1;
    }
  } else {
    if ((flags & O_TRUNC) && s_inodes[ino].type == RK_TYPE_FILE) {
      free_chain(s_inodes[ino].first_block);
      s_inodes[ino].first_block = BLK_EOF;
      s_inodes[ino].size = 0;
      s_inodes[ino].blocks = 0;
    }
  }

  for (int fd = 3; fd < RAMFS_MAX_FDS; fd++) {
    if (!s_fds[fd].used) {
      s_fds[fd].used = 1;
      s_fds[fd].inode = (uint16_t)ino;
      s_fds[fd].flags = flags;
      s_fds[fd].offset = (flags & O_APPEND) ? s_inodes[ino].size : 0;
      return fd;
    }
  }
  return -1;
}

int ramfs_close(int fd) {
  if (fd < 3 || fd >= RAMFS_MAX_FDS || !s_fds[fd].used) return -1;
  s_fds[fd].used = 0;
  return 0;
}

int ramfs_read(int fd, void *buf, uint32_t len) {
  if (fd < 3 || fd >= RAMFS_MAX_FDS || !s_fds[fd].used) return -1;
  uint16_t ino = s_fds[fd].inode;
  if (s_inodes[ino].type != RK_TYPE_FILE) return -1;
  int n = inode_read_at(ino, s_fds[fd].offset, buf, len);
  if (n > 0) s_fds[fd].offset += (uint32_t)n;
  return n;
}

int ramfs_write(int fd, const void *buf, uint32_t len) {
  if (fd < 3 || fd >= RAMFS_MAX_FDS || !s_fds[fd].used) return -1;
  uint16_t ino = s_fds[fd].inode;
  if (s_inodes[ino].type != RK_TYPE_FILE) return -1;
  if (s_fds[fd].flags & O_APPEND) s_fds[fd].offset = s_inodes[ino].size;
  int n = inode_write_at(ino, s_fds[fd].offset, buf, len);
  if (n > 0) s_fds[fd].offset += (uint32_t)n;
  return n;
}

int ramfs_stat(const char *path, struct rk_stat *st) {
  if (!st) return -1;
  int ino = lookup_path(path, NULL, NULL);
  if (ino < 0) return -1;
  st->type = s_inodes[ino].type;
  st->size = s_inodes[ino].size;
  st->blocks = s_inodes[ino].blocks;
  st->inode = (uint32_t)ino;
  return 0;
}

int ramfs_readdir(int fd, struct rk_dirent *ent) {
  if (!ent || fd < 3 || fd >= RAMFS_MAX_FDS || !s_fds[fd].used) return -1;
  uint16_t ino = s_fds[fd].inode;
  if (s_inodes[ino].type != RK_TYPE_DIR) return -1;

  struct dir_slot slot;
  while (s_fds[fd].offset + sizeof(slot) <= s_inodes[ino].size) {
    int n = inode_read_at(ino, s_fds[fd].offset, &slot, sizeof(slot));
    s_fds[fd].offset += sizeof(slot);
    if (n == (int)sizeof(slot) && slot.inode != 0) {
      k_memset(ent, 0, sizeof(*ent));
      k_strncpy(ent->name, slot.name, sizeof(ent->name) - 1);
      ent->type = s_inodes[slot.inode].type;
      ent->size = s_inodes[slot.inode].size;
      ent->inode = slot.inode;
      return 1;
    }
  }
  return 0;
}

int ramfs_unlink(const char *path) {
  int parent = -1;
  char name[30];
  int ino = lookup_path(path, &parent, name);
  if (ino <= 0 || parent < 0) return -1;
  if (s_inodes[ino].type == RK_TYPE_DIR && !dir_is_empty((uint16_t)ino)) return -1;
  if (dir_remove((uint16_t)parent, name) < 0) return -1;
  free_inode((uint16_t)ino);
  return 0;
}

int ramfs_chdir(const char *path) {
  char norm[128];
  if (ramfs_resolve_path(path, norm, sizeof(norm)) < 0) return -1;
  int ino = lookup_path(norm, NULL, NULL);
  if (ino < 0 || s_inodes[ino].type != RK_TYPE_DIR) return -1;
  s_cwd_inode = (uint16_t)ino;
  k_strcpy(s_cwd_path, norm);
  return 0;
}

void ramfs_getcwd(char *buf, size_t bufsz) {
  if (!buf || bufsz == 0) return;
  k_strncpy(buf, s_cwd_path, bufsz - 1);
  buf[bufsz - 1] = '\0';
}

void ramfs_close_user_fds(void) {
  for (int fd = 3; fd < RAMFS_MAX_FDS; fd++) {
    if (fd != g_stdout_fd) {
      s_fds[fd].used = 0;
    }
  }
}

void ramfs_sysinfo(struct rk_sysinfo *info) {
  if (!info) return;
  info->uptime_ms = g_ticks_10ms * 10U;
  info->ramfs_total_bytes = RAMFS_MAX_BLOCKS * RAMFS_BLK_SIZE;
  info->ramfs_used_bytes = s_used_blocks * RAMFS_BLK_SIZE;
  info->ramfs_inodes_used = s_used_inodes;
  info->ramfs_inodes_total = RAMFS_MAX_INODES;
  info->user_arena_bytes = USER_ARENA_SIZE;
}

int ramfs_unpack_initrd(const uint8_t *data, uint32_t size) {
  if (!data || size < 8) return -1;
  uint32_t magic;
  uint32_t count;
  k_memcpy(&magic, data, 4);
  k_memcpy(&count, data + 4, 4);
  if (magic != RKRD_MAGIC) return -1;

  uint32_t off = 8;
  for (uint32_t i = 0; i < count && off + 8 <= size; i++) {
    uint8_t etype = data[off];
    uint8_t plen = data[off + 1];
    uint32_t fsize;
    k_memcpy(&fsize, data + off + 4, 4);
    off += 8;
    if (off + plen + fsize > size) return -1;

    char path[256];
    k_memcpy(path, data + off, plen);
    path[plen] = '\0';
    off += plen;

    if (etype == RK_TYPE_DIR) {
      ramfs_mkdir(path);
    } else if (etype == RK_TYPE_FILE) {
      int fd = ramfs_open(path, O_WRONLY | O_CREAT | O_TRUNC);
      if (fd >= 0) {
        if (fsize > 0) ramfs_write(fd, data + off, fsize);
        ramfs_close(fd);
      }
    }
    off += fsize;
    while (off & 3U) off++;
  }
  return 0;
}
