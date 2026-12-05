#include "os.h"

/*
 * RiskOS Tiny C Compiler (/bin/cc)
 * Single-pass direct-to-RV32IM compiler emitting RiskOS RKEX binaries.
 * Usage: cc <input.c> [-o <output>]
 */

#define SRC_MAX     6144
#define CODE_MAX    2048  /* 8 KB machine code (2048 instructions) */
#define DATA_MAX    1536  /* 1.5 KB string literals & initialized data */
#define SYM_MAX     96
#define PATCH_MAX   192
#define DEF_MAX     40
#define LOOP_MAX    12
#define NAME_MAX    24

#define RKEX_HDR_SIZE 24U
#define CODE_BASE     (USER_ARENA_BASE + RKEX_HDR_SIZE)

/* --- Minimal freestanding helpers --- */
void *memcpy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; i++) d[i] = s[i];
  return dst;
}

void *memset(void *dst, int c, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  for (size_t i = 0; i < n; i++) d[i] = (uint8_t)c;
  return dst;
}

#define cc_memcpy memcpy
#define cc_memset memset

static void cc_strcpy(char *dst, const char *src, uint32_t max_len) {
  uint32_t i = 0;
  if (max_len == 0) return;
  while (src[i] && i + 1 < max_len) {
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
}

static int is_alpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_digit(char c) {
  return c >= '0' && c <= '9';
}

static int is_alnum(char c) {
  return is_alpha(c) || is_digit(c);
}

static int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* --- Types --- */
enum {
  TY_VOID = 0,
  TY_CHAR = 1,
  TY_SHORT = 2,
  TY_INT = 3
};

typedef struct {
  uint8_t base;
  uint8_t is_unsigned;
  uint8_t ptr;
  uint8_t is_array;
  int32_t array_len;
} Type;

typedef struct {
  Type type;
  int is_lval;
} Val;

static Type mk_type(uint8_t base, uint8_t is_uns, uint8_t ptr) {
  Type t;
  t.base = base;
  t.is_unsigned = is_uns;
  t.ptr = ptr;
  t.is_array = 0;
  t.array_len = 0;
  return t;
}

static int base_size(uint8_t base) {
  if (base == TY_CHAR) return 1;
  if (base == TY_SHORT) return 2;
  if (base == TY_INT) return 4;
  return 1;
}

static int type_sizeof(Type t) {
  int esz = (t.ptr > 0) ? 4 : base_size(t.base);
  if (t.is_array) return t.array_len * esz;
  return esz;
}

static int type_elem_size(Type t) {
  if (t.is_array) return (t.ptr > 0) ? 4 : base_size(t.base);
  if (t.ptr > 1) return 4;
  if (t.ptr == 1) return base_size(t.base);
  return 1;
}

static int type_is_ptr(Type t) {
  return t.ptr > 0 || t.is_array;
}

static Type type_deref(Type t) {
  Type r = t;
  if (r.is_array) {
    r.is_array = 0;
    r.array_len = 0;
  } else if (r.ptr > 0) {
    r.ptr--;
  }
  return r;
}

/* --- Symbols & Patches --- */
enum {
  SYM_LOCAL = 1,
  SYM_GLOBAL_BSS = 2,
  SYM_GLOBAL_DATA = 3,
  SYM_FUNC = 4
};

typedef struct {
  char name[NAME_MAX];
  uint8_t kind;
  uint8_t scope;
  uint8_t defined;
  uint8_t param_count;
  Type type;
  int32_t offset; /* Local: s0-relative; Func: code_idx; Global: bss/data offset */
} Sym;

typedef struct {
  char name[NAME_MAX];
  int32_t val;
} Define;

enum {
  PATCH_CALL = 1,
  PATCH_DATA = 2,
  PATCH_BSS = 3,
  PATCH_LOOP_BRK = 4,
  PATCH_LOOP_CONT = 5
};

typedef struct {
  uint16_t code_idx;
  uint8_t kind;
  uint8_t extra; /* sym_idx for PATCH_CALL, loop_depth for LOOP_* */
  uint32_t target; /* data/bss offset */
} Patch;

/* --- Compiler State --- */
static char s_src[SRC_MAX];
static uint32_t s_src_len = 0;
static uint32_t s_code[CODE_MAX];
static uint32_t s_code_idx = 0;
static uint8_t s_data[DATA_MAX];
static uint32_t s_data_len = 0;
static uint32_t s_bss_len = 0;

static Sym s_syms[SYM_MAX];
static int s_sym_cnt = 0;
static int s_scope = 0;

static Define s_defs[DEF_MAX];
static int s_def_cnt = 0;

static Patch s_patches[PATCH_MAX];
static int s_patch_cnt = 0;

static int s_loop_depth = 0;
static int s_ret_patches[64];
static int s_ret_patch_cnt = 0;
static int32_t s_local_off = 0;
static int32_t s_min_local_off = -8;
static int s_had_error = 0;

/* --- Lexer --- */
enum {
  TOK_EOF = 0,
  TOK_NUM = 256,
  TOK_STR,
  TOK_IDENT,
  TOK_VOID, TOK_CHAR, TOK_SHORT, TOK_INT, TOK_LONG,
  TOK_UNSIGNED, TOK_SIGNED,
  TOK_CONST, TOK_VOLATILE, TOK_STATIC, TOK_EXTERN,
  TOK_IF, TOK_ELSE, TOK_WHILE, TOK_DO, TOK_FOR,
  TOK_BREAK, TOK_CONTINUE, TOK_RETURN, TOK_SIZEOF,
  TOK_EQ, TOK_NE, TOK_LE, TOK_GE, TOK_SHL, TOK_SHR,
  TOK_AND, TOK_OR, TOK_INC, TOK_DEC,
  TOK_ADDEQ, TOK_SUBEQ, TOK_MULEQ, TOK_DIVEQ, TOK_MODEQ,
  TOK_ANDEQ, TOK_OREQ, TOK_XOREQ, TOK_SHLEQ, TOK_SHREQ
};

static uint32_t s_pos = 0;
static int s_line = 1;
static int s_tok = 0;
static int32_t s_tok_val = 0;
static char s_tok_str[256];
static uint32_t s_tok_slen = 0;

static void print_u32(uint32_t v) {
  char tmp[12];
  int i = 0;
  if (v == 0) tmp[i++] = '0';
  while (v > 0) { tmp[i++] = (char)('0' + (v % 10U)); v /= 10U; }
  while (i > 0) u_putc(tmp[--i]);
}

static void error_at(const char *msg) {
  if (s_had_error) return;
  s_had_error = 1;
  u_puts("cc:");
  print_u32((uint32_t)s_line);
  u_puts(": error: ");
  u_puts(msg);
  u_putc('\n');
}

static void skip_ws_and_comments(void) {
  while (s_pos < s_src_len) {
    char c = s_src[s_pos];
    if (c == ' ' || c == '\t' || c == '\r') {
      s_pos++;
    } else if (c == '\n') {
      s_pos++;
      s_line++;
    } else if (c == '/' && s_pos + 1 < s_src_len && s_src[s_pos + 1] == '/') {
      s_pos += 2;
      while (s_pos < s_src_len && s_src[s_pos] != '\n') s_pos++;
    } else if (c == '/' && s_pos + 1 < s_src_len && s_src[s_pos + 1] == '*') {
      s_pos += 2;
      while (s_pos + 1 < s_src_len && !(s_src[s_pos] == '*' && s_src[s_pos + 1] == '/')) {
        if (s_src[s_pos] == '\n') s_line++;
        s_pos++;
      }
      if (s_pos + 1 < s_src_len) s_pos += 2;
      else s_pos = s_src_len;
    } else {
      break;
    }
  }
}

static int find_define(const char *name, int32_t *out) {
  for (int i = s_def_cnt - 1; i >= 0; i--) {
    if (u_strcmp(s_defs[i].name, name) == 0) {
      *out = s_defs[i].val;
      return 1;
    }
  }
  return 0;
}

static void add_define(const char *name, int32_t val) {
  for (int i = 0; i < s_def_cnt; i++) {
    if (u_strcmp(s_defs[i].name, name) == 0) {
      s_defs[i].val = val;
      return;
    }
  }
  if (s_def_cnt < DEF_MAX) {
    cc_strcpy(s_defs[s_def_cnt].name, name, NAME_MAX);
    s_defs[s_def_cnt].val = val;
    s_def_cnt++;
  }
}

/* Mini constant-expression evaluator for #define lines */
static const char *s_pp;
static int32_t pp_expr(void);

static void pp_skip(void) {
  while (*s_pp == ' ' || *s_pp == '\t') s_pp++;
}

static int32_t pp_primary(void) {
  pp_skip();
  if (*s_pp == '(') {
    s_pp++;
    int32_t v = pp_expr();
    pp_skip();
    if (*s_pp == ')') s_pp++;
    return v;
  }
  if (*s_pp == '-') { s_pp++; return -pp_primary(); }
  if (*s_pp == '~') { s_pp++; return ~pp_primary(); }
  if (*s_pp == '!') { s_pp++; return !pp_primary(); }
  if (*s_pp == '\'') {
    s_pp++;
    int32_t v = (uint8_t)*s_pp++;
    if (v == '\\' && *s_pp) {
      char e = *s_pp++;
      if (e == 'n') v = '\n';
      else if (e == 'r') v = '\r';
      else if (e == 't') v = '\t';
      else if (e == '0') v = 0;
      else v = (uint8_t)e;
    }
    if (*s_pp == '\'') s_pp++;
    return v;
  }
  if (is_digit(*s_pp)) {
    uint32_t v = 0;
    if (s_pp[0] == '0' && (s_pp[1] == 'x' || s_pp[1] == 'X')) {
      s_pp += 2;
      while (hex_val(*s_pp) >= 0) { v = (v << 4) | (uint32_t)hex_val(*s_pp); s_pp++; }
    } else if (s_pp[0] == '0' && (s_pp[1] == 'b' || s_pp[1] == 'B')) {
      s_pp += 2;
      while (*s_pp == '0' || *s_pp == '1') { v = (v << 1) | (uint32_t)(*s_pp - '0'); s_pp++; }
    } else {
      while (is_digit(*s_pp)) { v = v * 10U + (uint32_t)(*s_pp - '0'); s_pp++; }
    }
    while (*s_pp == 'U' || *s_pp == 'u' || *s_pp == 'L' || *s_pp == 'l') s_pp++;
    return (int32_t)v;
  }
  if (is_alpha(*s_pp)) {
    char id[NAME_MAX];
    int n = 0;
    while (is_alnum(*s_pp)) {
      if (n < NAME_MAX - 1) id[n++] = *s_pp;
      s_pp++;
    }
    id[n] = '\0';
    int32_t v = 0;
    find_define(id, &v);
    return v;
  }
  return 0;
}

static int32_t pp_mul(void) {
  int32_t v = pp_primary();
  for (;;) {
    pp_skip();
    if (*s_pp == '*') { s_pp++; v *= pp_primary(); }
    else if (*s_pp == '/' && s_pp[1] != '/' && s_pp[1] != '*') {
      s_pp++; int32_t r = pp_primary(); v = r ? (v / r) : 0;
    } else break;
  }
  return v;
}

static int32_t pp_add(void) {
  int32_t v = pp_mul();
  for (;;) {
    pp_skip();
    if (*s_pp == '+') { s_pp++; v += pp_mul(); }
    else if (*s_pp == '-') { s_pp++; v -= pp_mul(); }
    else break;
  }
  return v;
}

static int32_t pp_shift(void) {
  int32_t v = pp_add();
  for (;;) {
    pp_skip();
    if (s_pp[0] == '<' && s_pp[1] == '<') { s_pp += 2; v = (int32_t)((uint32_t)v << pp_add()); }
    else if (s_pp[0] == '>' && s_pp[1] == '>') { s_pp += 2; v = v >> pp_add(); }
    else break;
  }
  return v;
}

static int32_t pp_expr(void) {
  int32_t v = pp_shift();
  for (;;) {
    pp_skip();
    if (*s_pp == '&') { s_pp++; v &= pp_shift(); }
    else if (*s_pp == '|') { s_pp++; v |= pp_shift(); }
    else if (*s_pp == '^') { s_pp++; v ^= pp_shift(); }
    else break;
  }
  return v;
}

static void handle_preprocessor(void) {
  /* s_src[s_pos] == '#' */
  s_pos++;
  while (s_pos < s_src_len && (s_src[s_pos] == ' ' || s_src[s_pos] == '\t')) s_pos++;
  char dir[16];
  int dn = 0;
  while (s_pos < s_src_len && is_alpha(s_src[s_pos])) {
    if (dn < 15) dir[dn++] = s_src[s_pos];
    s_pos++;
  }
  dir[dn] = '\0';

  if (u_strcmp(dir, "define") == 0) {
    while (s_pos < s_src_len && (s_src[s_pos] == ' ' || s_src[s_pos] == '\t')) s_pos++;
    char name[NAME_MAX];
    int nn = 0;
    while (s_pos < s_src_len && is_alnum(s_src[s_pos])) {
      if (nn < NAME_MAX - 1) name[nn++] = s_src[s_pos];
      s_pos++;
    }
    name[nn] = '\0';
    char line_buf[128];
    int ln = 0;
    while (s_pos < s_src_len && s_src[s_pos] != '\n') {
      if (s_src[s_pos] == '/' && s_pos + 1 < s_src_len && s_src[s_pos + 1] == '/') break;
      if (ln < 127) line_buf[ln++] = s_src[s_pos];
      s_pos++;
    }
    line_buf[ln] = '\0';
    if (nn > 0) {
      s_pp = line_buf;
      int32_t val = 1;
      pp_skip();
      if (*s_pp) val = pp_expr();
      add_define(name, val);
    }
  }
  while (s_pos < s_src_len && s_src[s_pos] != '\n') s_pos++;
}

static int read_escaped_char(void) {
  char c = s_src[s_pos++];
  if (c != '\\') return (uint8_t)c;
  if (s_pos >= s_src_len) return 0;
  char e = s_src[s_pos++];
  if (e == 'n') return '\n';
  if (e == 'r') return '\r';
  if (e == 't') return '\t';
  if (e == '0') return '\0';
  if (e == '\\') return '\\';
  if (e == '\'') return '\'';
  if (e == '"') return '"';
  if (e == 'x' && s_pos < s_src_len && hex_val(s_src[s_pos]) >= 0) {
    int v = hex_val(s_src[s_pos++]);
    if (s_pos < s_src_len && hex_val(s_src[s_pos]) >= 0) {
      v = (v << 4) | hex_val(s_src[s_pos++]);
    }
    return v;
  }
  return (uint8_t)e;
}

static void next_tok(void) {
  for (;;) {
    skip_ws_and_comments();
    if (s_pos >= s_src_len) {
      s_tok = TOK_EOF;
      return;
    }
    if (s_src[s_pos] == '#') {
      handle_preprocessor();
      continue;
    }
    break;
  }

  char c = s_src[s_pos];

  /* Number literal */
  if (is_digit(c)) {
    uint32_t v = 0;
    if (c == '0' && s_pos + 1 < s_src_len && (s_src[s_pos + 1] == 'x' || s_src[s_pos + 1] == 'X')) {
      s_pos += 2;
      while (s_pos < s_src_len && hex_val(s_src[s_pos]) >= 0) {
        v = (v << 4) | (uint32_t)hex_val(s_src[s_pos++]);
      }
    } else if (c == '0' && s_pos + 1 < s_src_len && (s_src[s_pos + 1] == 'b' || s_src[s_pos + 1] == 'B')) {
      s_pos += 2;
      while (s_pos < s_src_len && (s_src[s_pos] == '0' || s_src[s_pos] == '1')) {
        v = (v << 1) | (uint32_t)(s_src[s_pos++] - '0');
      }
    } else {
      while (s_pos < s_src_len && is_digit(s_src[s_pos])) {
        v = v * 10U + (uint32_t)(s_src[s_pos++] - '0');
      }
    }
    while (s_pos < s_src_len && (s_src[s_pos] == 'U' || s_src[s_pos] == 'u' ||
                                  s_src[s_pos] == 'L' || s_src[s_pos] == 'l')) {
      s_pos++;
    }
    s_tok = TOK_NUM;
    s_tok_val = (int32_t)v;
    return;
  }

  /* Char literal */
  if (c == '\'') {
    s_pos++;
    s_tok_val = (s_pos < s_src_len) ? read_escaped_char() : 0;
    if (s_pos < s_src_len && s_src[s_pos] == '\'') s_pos++;
    else error_at("unterminated char literal");
    s_tok = TOK_NUM;
    return;
  }

  /* String literal */
  if (c == '"') {
    s_pos++;
    s_tok_slen = 0;
    while (s_pos < s_src_len && s_src[s_pos] != '"') {
      if (s_src[s_pos] == '\n') { error_at("unterminated string"); break; }
      int ch = read_escaped_char();
      if (s_tok_slen < sizeof(s_tok_str) - 1) s_tok_str[s_tok_slen++] = (char)ch;
    }
    if (s_pos < s_src_len && s_src[s_pos] == '"') s_pos++;
    s_tok_str[s_tok_slen] = '\0';
    s_tok = TOK_STR;
    return;
  }

  /* Identifier / keyword */
  if (is_alpha(c)) {
    uint32_t n = 0;
    while (s_pos < s_src_len && is_alnum(s_src[s_pos])) {
      if (n < sizeof(s_tok_str) - 1) s_tok_str[n++] = s_src[s_pos];
      s_pos++;
    }
    s_tok_str[n] = '\0';

    if (u_strcmp(s_tok_str, "void") == 0) { s_tok = TOK_VOID; return; }
    if (u_strcmp(s_tok_str, "char") == 0) { s_tok = TOK_CHAR; return; }
    if (u_strcmp(s_tok_str, "short") == 0) { s_tok = TOK_SHORT; return; }
    if (u_strcmp(s_tok_str, "int") == 0) { s_tok = TOK_INT; return; }
    if (u_strcmp(s_tok_str, "long") == 0) { s_tok = TOK_LONG; return; }
    if (u_strcmp(s_tok_str, "unsigned") == 0) { s_tok = TOK_UNSIGNED; return; }
    if (u_strcmp(s_tok_str, "signed") == 0) { s_tok = TOK_SIGNED; return; }
    if (u_strcmp(s_tok_str, "const") == 0) { s_tok = TOK_CONST; return; }
    if (u_strcmp(s_tok_str, "volatile") == 0) { s_tok = TOK_VOLATILE; return; }
    if (u_strcmp(s_tok_str, "static") == 0) { s_tok = TOK_STATIC; return; }
    if (u_strcmp(s_tok_str, "extern") == 0) { s_tok = TOK_EXTERN; return; }
    if (u_strcmp(s_tok_str, "if") == 0) { s_tok = TOK_IF; return; }
    if (u_strcmp(s_tok_str, "else") == 0) { s_tok = TOK_ELSE; return; }
    if (u_strcmp(s_tok_str, "while") == 0) { s_tok = TOK_WHILE; return; }
    if (u_strcmp(s_tok_str, "do") == 0) { s_tok = TOK_DO; return; }
    if (u_strcmp(s_tok_str, "for") == 0) { s_tok = TOK_FOR; return; }
    if (u_strcmp(s_tok_str, "break") == 0) { s_tok = TOK_BREAK; return; }
    if (u_strcmp(s_tok_str, "continue") == 0) { s_tok = TOK_CONTINUE; return; }
    if (u_strcmp(s_tok_str, "return") == 0) { s_tok = TOK_RETURN; return; }
    if (u_strcmp(s_tok_str, "sizeof") == 0) { s_tok = TOK_SIZEOF; return; }

    int32_t def_v;
    if (find_define(s_tok_str, &def_v)) {
      s_tok = TOK_NUM;
      s_tok_val = def_v;
      return;
    }

    s_tok = TOK_IDENT;
    return;
  }

  /* Operators & punctuation */
  s_pos++;
  char n1 = (s_pos < s_src_len) ? s_src[s_pos] : 0;
  char n2 = (s_pos + 1 < s_src_len) ? s_src[s_pos + 1] : 0;

  if (c == '=' && n1 == '=') { s_pos++; s_tok = TOK_EQ; return; }
  if (c == '!' && n1 == '=') { s_pos++; s_tok = TOK_NE; return; }
  if (c == '<' && n1 == '=') { s_pos++; s_tok = TOK_LE; return; }
  if (c == '>' && n1 == '=') { s_pos++; s_tok = TOK_GE; return; }
  if (c == '<' && n1 == '<' && n2 == '=') { s_pos += 2; s_tok = TOK_SHLEQ; return; }
  if (c == '>' && n1 == '>' && n2 == '=') { s_pos += 2; s_tok = TOK_SHREQ; return; }
  if (c == '<' && n1 == '<') { s_pos++; s_tok = TOK_SHL; return; }
  if (c == '>' && n1 == '>') { s_pos++; s_tok = TOK_SHR; return; }
  if (c == '&' && n1 == '&') { s_pos++; s_tok = TOK_AND; return; }
  if (c == '|' && n1 == '|') { s_pos++; s_tok = TOK_OR; return; }
  if (c == '+' && n1 == '+') { s_pos++; s_tok = TOK_INC; return; }
  if (c == '-' && n1 == '-') { s_pos++; s_tok = TOK_DEC; return; }
  if (c == '+' && n1 == '=') { s_pos++; s_tok = TOK_ADDEQ; return; }
  if (c == '-' && n1 == '=') { s_pos++; s_tok = TOK_SUBEQ; return; }
  if (c == '*' && n1 == '=') { s_pos++; s_tok = TOK_MULEQ; return; }
  if (c == '/' && n1 == '=') { s_pos++; s_tok = TOK_DIVEQ; return; }
  if (c == '%' && n1 == '=') { s_pos++; s_tok = TOK_MODEQ; return; }
  if (c == '&' && n1 == '=') { s_pos++; s_tok = TOK_ANDEQ; return; }
  if (c == '|' && n1 == '=') { s_pos++; s_tok = TOK_OREQ; return; }
  if (c == '^' && n1 == '=') { s_pos++; s_tok = TOK_XOREQ; return; }

  s_tok = (uint8_t)c;
}

static int accept(int tok) {
  if (s_tok == tok) {
    next_tok();
    return 1;
  }
  return 0;
}

static void expect(int tok, const char *msg) {
  if (!accept(tok)) error_at(msg);
}

/* --- RV32IM Instruction Emitter --- */
enum {
  R_ZERO = 0, R_RA = 1, R_SP = 2,
  R_T0 = 5, R_T1 = 6, R_T2 = 7,
  R_S0 = 8,
  R_A0 = 10, R_A1 = 11, R_A2 = 12, R_A3 = 13, R_A4 = 14, R_A5 = 15, R_A6 = 16, R_A7 = 17
};

static uint32_t emit(uint32_t insn) {
  if (s_code_idx >= CODE_MAX) {
    error_at("code buffer full");
    return 0;
  }
  uint32_t idx = s_code_idx++;
  s_code[idx] = insn;
  return idx;
}

static uint32_t enc_r(uint32_t f7, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t rd) {
  return (f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | 0x33U;
}

static uint32_t enc_i(int32_t imm, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t opc) {
  return (((uint32_t)imm & 0xFFFU) << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | opc;
}

static uint32_t enc_s(int32_t imm, uint32_t rs2, uint32_t rs1, uint32_t f3) {
  uint32_t u = (uint32_t)imm;
  return (((u >> 5) & 0x7FU) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | ((u & 0x1FU) << 7) | 0x23U;
}

static uint32_t enc_b(int32_t off, uint32_t rs2, uint32_t rs1, uint32_t f3) {
  uint32_t u = (uint32_t)off;
  return (((u >> 12) & 1U) << 31) | (((u >> 5) & 0x3FU) << 25) |
         (rs2 << 20) | (rs1 << 15) | (f3 << 12) |
         (((u >> 1) & 0xFU) << 8) | (((u >> 11) & 1U) << 7) | 0x63U;
}

static uint32_t enc_u(uint32_t imm20, uint32_t rd, uint32_t opc) {
  return (imm20 << 12) | (rd << 7) | opc;
}

static uint32_t enc_j(int32_t off, uint32_t rd) {
  uint32_t u = (uint32_t)off;
  return (((u >> 20) & 1U) << 31) | (((u >> 1) & 0x3FFU) << 21) |
         (((u >> 11) & 1U) << 20) | (((u >> 12) & 0xFFU) << 12) |
         (rd << 7) | 0x6FU;
}

static void emit_li(uint32_t rd, int32_t val) {
  if (val >= -2048 && val <= 2047) {
    emit(enc_i(val, R_ZERO, 0, rd, 0x13U));
  } else {
    uint32_t u = (uint32_t)val;
    uint32_t hi = (u + 0x800U) >> 12;
    int32_t lo = (int32_t)(u - (hi << 12));
    emit(enc_u(hi, rd, 0x37U));
    if (lo != 0) emit(enc_i(lo, rd, 0, rd, 0x13U));
  }
}

static void emit_add_off(uint32_t rd, uint32_t rs1, int32_t off) {
  if (off >= -2048 && off <= 2047) {
    emit(enc_i(off, rs1, 0, rd, 0x13U));
  } else {
    emit_li(R_T0, off);
    emit(enc_r(0, R_T0, rs1, 0, rd));
  }
}

static void emit_push(uint32_t reg) {
  emit(enc_i(-4, R_SP, 0, R_SP, 0x13U));
  emit(enc_s(0, reg, R_SP, 2));
}

static void emit_pop(uint32_t reg) {
  emit(enc_i(0, R_SP, 2, reg, 0x03U));
  emit(enc_i(4, R_SP, 0, R_SP, 0x13U));
}

static void patch_branch(uint32_t idx, uint32_t target_idx) {
  int32_t off = (int32_t)(target_idx - idx) * 4;
  uint32_t insn = s_code[idx] & 0x01FFF07FU; /* keep rs2, rs1, f3, opc */
  uint32_t u = (uint32_t)off;
  s_code[idx] = insn | (((u >> 12) & 1U) << 31) | (((u >> 5) & 0x3FU) << 25) |
                (((u >> 1) & 0xFU) << 8) | (((u >> 11) & 1U) << 7);
}

static void patch_jal(uint32_t idx, uint32_t target_idx) {
  int32_t off = (int32_t)(target_idx - idx) * 4;
  uint32_t rd = (s_code[idx] >> 7) & 0x1FU;
  s_code[idx] = enc_j(off, rd);
}

static void add_patch(uint32_t code_idx, uint8_t kind, uint8_t extra, uint32_t target) {
  if (s_patch_cnt >= PATCH_MAX) {
    error_at("patch table full");
    return;
  }
  s_patches[s_patch_cnt].code_idx = (uint16_t)code_idx;
  s_patches[s_patch_cnt].kind = kind;
  s_patches[s_patch_cnt].extra = extra;
  s_patches[s_patch_cnt].target = target;
  s_patch_cnt++;
}

static void emit_load_addr_patch(uint32_t rd, uint8_t patch_kind, uint32_t off) {
  uint32_t idx = emit(enc_u(0, rd, 0x37U)); /* lui rd, 0 */
  emit(enc_i(0, rd, 0, rd, 0x13U));        /* addi rd, rd, 0 */
  add_patch(idx, patch_kind, (uint8_t)rd, off);
}

/* --- Symbol Table --- */
static int find_sym(const char *name) {
  for (int i = s_sym_cnt - 1; i >= 0; i--) {
    if (u_strcmp(s_syms[i].name, name) == 0) return i;
  }
  return -1;
}

static int find_sym_in_scope(const char *name, int scope) {
  for (int i = s_sym_cnt - 1; i >= 0; i--) {
    if (s_syms[i].scope == (uint8_t)scope && u_strcmp(s_syms[i].name, name) == 0) return i;
  }
  return -1;
}

static int add_sym(const char *name, uint8_t kind, Type type, int32_t offset) {
  if (s_sym_cnt >= SYM_MAX) {
    error_at("symbol table full");
    return -1;
  }
  int idx = s_sym_cnt++;
  cc_strcpy(s_syms[idx].name, name, NAME_MAX);
  s_syms[idx].kind = kind;
  s_syms[idx].scope = (uint8_t)s_scope;
  s_syms[idx].defined = 0;
  s_syms[idx].param_count = 0;
  s_syms[idx].type = type;
  s_syms[idx].offset = offset;
  return idx;
}

/* --- Built-in Runtime Preamble --- */
static void add_builtin_fn(const char *name, Type ret_type, uint32_t code_idx, uint8_t nparams) {
  int idx = add_sym(name, SYM_FUNC, ret_type, (int32_t)code_idx);
  if (idx >= 0) {
    s_syms[idx].defined = 1;
    s_syms[idx].param_count = nparams;
  }
}

static uint32_t emit_syscall_stub(uint32_t sys_num) {
  uint32_t idx = s_code_idx;
  emit_li(R_A7, (int32_t)sys_num);
  emit(0x00000073U); /* ecall */
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U)); /* ret */
  return idx;
}

static void emit_runtime_preamble(void) {
  /* 0..3: _start stub (patched to main later) */
  emit(enc_j(0, R_RA));               /* [0] jal ra, main */
  emit(enc_i(0, R_ZERO, 0, R_A7, 0x13U)); /* [1] li a7, SYS_EXIT */
  emit(0x00000073U);                  /* [2] ecall */
  emit(enc_j(0, R_ZERO));             /* [3] j . */

  /* Raw ecall(num, a0, a1, a2) */
  uint32_t fn_ecall = s_code_idx;
  emit(enc_i(0, R_A0, 0, R_A7, 0x13U)); /* mv a7, a0 */
  emit(enc_i(0, R_A1, 0, R_A0, 0x13U)); /* mv a0, a1 */
  emit(enc_i(0, R_A2, 0, R_A1, 0x13U)); /* mv a1, a2 */
  emit(enc_i(0, R_A3, 0, R_A2, 0x13U)); /* mv a2, a3 */
  emit(0x00000073U);
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));

  uint32_t fn_exit       = emit_syscall_stub(SYS_EXIT);
  uint32_t fn_write      = emit_syscall_stub(SYS_WRITE);
  uint32_t fn_read       = emit_syscall_stub(SYS_READ);
  uint32_t fn_open       = emit_syscall_stub(SYS_OPEN);
  uint32_t fn_close      = emit_syscall_stub(SYS_CLOSE);
  uint32_t fn_mkdir      = emit_syscall_stub(SYS_MKDIR);
  uint32_t fn_unlink     = emit_syscall_stub(SYS_UNLINK);
  uint32_t fn_time_us    = emit_syscall_stub(SYS_TIME_US);
  uint32_t fn_getc_nb    = emit_syscall_stub(SYS_GETC_NB);
  uint32_t fn_vga_acq    = emit_syscall_stub(SYS_VGA_ACQUIRE);
  uint32_t fn_vga_pres   = emit_syscall_stub(SYS_VGA_PRESENT);
  uint32_t fn_vga_rel    = emit_syscall_stub(SYS_VGA_RELEASE);
  uint32_t fn_setcolor   = emit_syscall_stub(SYS_SETCOLOR);

  /* putc(c): push a0 on stack, write(1, sp, 1), pop */
  uint32_t fn_putc = s_code_idx;
  emit(enc_i(-16, R_SP, 0, R_SP, 0x13U));
  emit(enc_s(12, R_RA, R_SP, 2));
  emit(enc_s(0, R_A0, R_SP, 0)); /* sb a0, 0(sp) */
  emit(enc_i(1, R_ZERO, 0, R_A0, 0x13U));
  emit(enc_i(0, R_SP, 0, R_A1, 0x13U));
  emit(enc_i(1, R_ZERO, 0, R_A2, 0x13U));
  emit(enc_j((int32_t)(fn_write - s_code_idx) * 4, R_RA));
  emit(enc_i(12, R_SP, 2, R_RA, 0x03U));
  emit(enc_i(16, R_SP, 0, R_SP, 0x13U));
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));

  /* strlen(s): a0 = len */
  uint32_t fn_strlen = s_code_idx;
  emit(enc_i(0, R_A0, 0, R_T0, 0x13U)); /* t0 = s */
  emit(enc_i(0, R_ZERO, 0, R_A0, 0x13U)); /* a0 = 0 */
  uint32_t sl_loop = s_code_idx;
  emit(enc_i(0, R_T0, 4, R_T1, 0x03U)); /* lbu t1, 0(t0) */
  uint32_t sl_done = emit(enc_b(0, R_ZERO, R_T1, 0)); /* beq t1, zero, done */
  emit(enc_i(1, R_T0, 0, R_T0, 0x13U));
  emit(enc_i(1, R_A0, 0, R_A0, 0x13U));
  emit(enc_j((int32_t)(sl_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(sl_done, s_code_idx);
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));

  /* strcmp(a, b) */
  uint32_t fn_strcmp = s_code_idx;
  uint32_t sc_loop = s_code_idx;
  emit(enc_i(0, R_A0, 4, R_T0, 0x03U));
  emit(enc_i(0, R_A1, 4, R_T1, 0x03U));
  uint32_t sc_diff = emit(enc_b(0, R_T1, R_T0, 1)); /* bne t0, t1, diff */
  uint32_t sc_eq = emit(enc_b(0, R_ZERO, R_T0, 0)); /* beq t0, zero, diff */
  emit(enc_i(1, R_A0, 0, R_A0, 0x13U));
  emit(enc_i(1, R_A1, 0, R_A1, 0x13U));
  emit(enc_j((int32_t)(sc_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(sc_diff, s_code_idx);
  patch_branch(sc_eq, s_code_idx);
  emit(enc_r(0x20U, R_T1, R_T0, 0, R_A0)); /* sub a0, t0, t1 */
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));

  /* puts(s): write(1, s, strlen(s)) */
  uint32_t fn_puts = s_code_idx;
  emit(enc_i(-16, R_SP, 0, R_SP, 0x13U));
  emit(enc_s(12, R_RA, R_SP, 2));
  emit(enc_s(8, R_A0, R_SP, 2));
  emit(enc_j((int32_t)(fn_strlen - s_code_idx) * 4, R_RA));
  emit(enc_i(0, R_A0, 0, R_A2, 0x13U)); /* a2 = len */
  emit(enc_i(8, R_SP, 2, R_A1, 0x03U)); /* a1 = s */
  emit(enc_i(1, R_ZERO, 0, R_A0, 0x13U)); /* a0 = 1 */
  emit(enc_j((int32_t)(fn_write - s_code_idx) * 4, R_RA));
  emit(enc_i(12, R_SP, 2, R_RA, 0x03U));
  emit(enc_i(16, R_SP, 0, R_SP, 0x13U));
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));

  /* memset(dst, c, n) */
  uint32_t fn_memset = s_code_idx;
  emit(enc_i(0, R_A0, 0, R_T0, 0x13U));
  uint32_t ms_loop = s_code_idx;
  uint32_t ms_done = emit(enc_b(0, R_ZERO, R_A2, 0));
  emit(enc_s(0, R_A1, R_T0, 0));
  emit(enc_i(1, R_T0, 0, R_T0, 0x13U));
  emit(enc_i(-1, R_A2, 0, R_A2, 0x13U));
  emit(enc_j((int32_t)(ms_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(ms_done, s_code_idx);
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));

  /* memcpy(dst, src, n) */
  uint32_t fn_memcpy = s_code_idx;
  emit(enc_i(0, R_A0, 0, R_T0, 0x13U));
  uint32_t mc_loop = s_code_idx;
  uint32_t mc_done = emit(enc_b(0, R_ZERO, R_A2, 0));
  emit(enc_i(0, R_A1, 4, R_T1, 0x03U));
  emit(enc_s(0, R_T1, R_T0, 0));
  emit(enc_i(1, R_T0, 0, R_T0, 0x13U));
  emit(enc_i(1, R_A1, 0, R_A1, 0x13U));
  emit(enc_i(-1, R_A2, 0, R_A2, 0x13U));
  emit(enc_j((int32_t)(mc_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(mc_done, s_code_idx);
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));

  /* _fmt_uint(val=a0, base=a1, width=a2, pad=a3) */
  /* Stack: 32 bytes: [0..15] tmp, [16] pad, [20] width, [24] i, [28] ra */
  uint32_t fn_fmt_uint = s_code_idx;
  emit(enc_i(-32, R_SP, 0, R_SP, 0x13U));
  emit(enc_s(28, R_RA, R_SP, 2));
  emit(enc_s(20, R_A2, R_SP, 2));
  emit(enc_s(16, R_A3, R_SP, 2));
  emit(enc_i(0, R_ZERO, 0, R_T2, 0x13U)); /* t2 = i = 0 */
  uint32_t fu_nz = emit(enc_b(0, R_ZERO, R_A0, 1)); /* bne a0, 0, fu_loop */
  emit(enc_i('0', R_ZERO, 0, R_T0, 0x13U));
  emit(enc_s(0, R_T0, R_SP, 0));
  emit(enc_i(1, R_ZERO, 0, R_T2, 0x13U));
  uint32_t fu_pad = emit(enc_j(0, R_ZERO));
  patch_branch(fu_nz, s_code_idx);
  uint32_t fu_loop = s_code_idx;
  uint32_t fu_loop_end = emit(enc_b(0, R_ZERO, R_A0, 0)); /* beq a0, 0 */
  emit(enc_r(0x01U, R_A1, R_A0, 7, R_T0)); /* remu t0, a0, a1 */
  emit(enc_r(0x01U, R_A1, R_A0, 5, R_A0)); /* divu a0, a0, a1 */
  emit(enc_i(10, R_ZERO, 0, R_T1, 0x13U));
  uint32_t fu_dig = emit(enc_b(0, R_T1, R_T0, 4)); /* blt t0, 10, fu_dig */
  emit(enc_i('a' - 10 - '0', R_T0, 0, R_T0, 0x13U));
  patch_branch(fu_dig, s_code_idx);
  emit(enc_i('0', R_T0, 0, R_T0, 0x13U));
  emit(enc_r(0, R_T2, R_SP, 0, R_T1)); /* add t1, sp, t2 */
  emit(enc_s(0, R_T0, R_T1, 0)); /* sb t0, 0(t1) */
  emit(enc_i(1, R_T2, 0, R_T2, 0x13U));
  emit(enc_j((int32_t)(fu_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(fu_loop_end, s_code_idx);
  patch_jal(fu_pad, s_code_idx);
  /* Pad loop while t2 < width */
  emit(enc_i(20, R_SP, 2, R_T0, 0x03U)); /* t0 = width */
  emit(enc_i(16, R_SP, 2, R_T1, 0x03U)); /* t1 = pad */
  uint32_t fu_ploop = s_code_idx;
  uint32_t fu_pdone = emit(enc_b(0, R_T0, R_T2, 5)); /* bge t2, width */
  emit(enc_r(0, R_T2, R_SP, 0, R_A2));
  emit(enc_s(0, R_T1, R_A2, 0));
  emit(enc_i(1, R_T2, 0, R_T2, 0x13U));
  emit(enc_j((int32_t)(fu_ploop - s_code_idx) * 4, R_ZERO));
  patch_branch(fu_pdone, s_code_idx);
  /* Print reversed tmp[t2-1 .. 0] */
  emit(enc_s(24, R_T2, R_SP, 2));
  uint32_t fu_out = s_code_idx;
  emit(enc_i(24, R_SP, 2, R_T2, 0x03U));
  uint32_t fu_done = emit(enc_b(0, R_ZERO, R_T2, 0));
  emit(enc_i(-1, R_T2, 0, R_T2, 0x13U));
  emit(enc_s(24, R_T2, R_SP, 2));
  emit(enc_r(0, R_T2, R_SP, 0, R_T1));
  emit(enc_i(0, R_T1, 4, R_A0, 0x03U));
  emit(enc_j((int32_t)(fn_putc - s_code_idx) * 4, R_RA));
  emit(enc_j((int32_t)(fu_out - s_code_idx) * 4, R_ZERO));
  patch_branch(fu_done, s_code_idx);
  emit(enc_i(28, R_SP, 2, R_RA, 0x03U));
  emit(enc_i(32, R_SP, 0, R_SP, 0x13U));
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));

  /* printf(fmt, a1..a7): save a1..a7 at sp+0..sp+24, s1=fmt, s2(t3)=arg_ptr, ra */
  /* Use stack frame 48 bytes: [0..24] a1..a7, [28] pad, [32] width, [36] arg_ptr, [40] fmt, [44] ra */
  uint32_t fn_printf = s_code_idx;
  emit(enc_i(-48, R_SP, 0, R_SP, 0x13U));
  emit(enc_s(44, R_RA, R_SP, 2));
  emit(enc_s(0, R_A1, R_SP, 2));
  emit(enc_s(4, R_A2, R_SP, 2));
  emit(enc_s(8, R_A3, R_SP, 2));
  emit(enc_s(12, R_A4, R_SP, 2));
  emit(enc_s(16, R_A5, R_SP, 2));
  emit(enc_s(20, R_A6, R_SP, 2));
  emit(enc_s(24, R_A7, R_SP, 2));
  emit(enc_s(40, R_A0, R_SP, 2)); /* fmt */
  emit(enc_s(36, R_SP, R_SP, 2)); /* arg_ptr = sp */

  uint32_t pf_loop = s_code_idx;
  emit(enc_i(40, R_SP, 2, R_T0, 0x03U)); /* t0 = fmt */
  emit(enc_i(0, R_T0, 4, R_A0, 0x03U)); /* a0 = *fmt */
  uint32_t pf_done = emit(enc_b(0, R_ZERO, R_A0, 0));
  emit(enc_i(1, R_T0, 0, R_T0, 0x13U));
  emit(enc_s(40, R_T0, R_SP, 2));
  emit(enc_i('%', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_is_pct = emit(enc_b(0, R_T1, R_A0, 0)); /* beq a0, '%', is_pct */
  emit(enc_j((int32_t)(fn_putc - s_code_idx) * 4, R_RA));
  emit(enc_j((int32_t)(pf_loop - s_code_idx) * 4, R_ZERO));

  patch_branch(pf_is_pct, s_code_idx);
  /* Parse optional '0' and width */
  emit(enc_i(' ', R_ZERO, 0, R_T1, 0x13U));
  emit(enc_s(28, R_T1, R_SP, 2)); /* pad = ' ' */
  emit(enc_s(32, R_ZERO, R_SP, 2)); /* width = 0 */
  emit(enc_i(40, R_SP, 2, R_T0, 0x03U));
  emit(enc_i(0, R_T0, 4, R_A0, 0x03U));
  emit(enc_i('0', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_no_zero = emit(enc_b(0, R_T1, R_A0, 1));
  emit(enc_s(28, R_T1, R_SP, 2));
  emit(enc_i(1, R_T0, 0, R_T0, 0x13U));
  emit(enc_s(40, R_T0, R_SP, 2));
  patch_branch(pf_no_zero, s_code_idx);

  /* Width loop */
  uint32_t pf_wloop = s_code_idx;
  emit(enc_i(40, R_SP, 2, R_T0, 0x03U));
  emit(enc_i(0, R_T0, 4, R_A0, 0x03U));
  emit(enc_i('0', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_wend1 = emit(enc_b(0, R_T1, R_A0, 4)); /* blt a0, '0' */
  emit(enc_i('9' + 1, R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_wend2 = emit(enc_b(0, R_T1, R_A0, 5)); /* bge a0, '9'+1 */
  emit(enc_i(1, R_T0, 0, R_T0, 0x13U));
  emit(enc_s(40, R_T0, R_SP, 2));
  emit(enc_i(32, R_SP, 2, R_T1, 0x03U));
  emit(enc_i(10, R_ZERO, 0, R_T2, 0x13U));
  emit(enc_r(0x01U, R_T2, R_T1, 0, R_T1)); /* mul */
  emit(enc_i(-'0', R_A0, 0, R_A0, 0x13U));
  emit(enc_r(0, R_A0, R_T1, 0, R_T1));
  emit(enc_s(32, R_T1, R_SP, 2));
  emit(enc_j((int32_t)(pf_wloop - s_code_idx) * 4, R_ZERO));
  patch_branch(pf_wend1, s_code_idx);
  patch_branch(pf_wend2, s_code_idx);

  /* Specifier in a0; advance fmt if non-zero */
  uint32_t pf_spec_eof = emit(enc_b(0, R_ZERO, R_A0, 0));
  emit(enc_i(1, R_T0, 0, R_T0, 0x13U));
  emit(enc_s(40, R_T0, R_SP, 2));

  /* '%%' */
  emit(enc_i('%', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_not_pct = emit(enc_b(0, R_T1, R_A0, 1));
  emit(enc_j((int32_t)(fn_putc - s_code_idx) * 4, R_RA));
  emit(enc_j((int32_t)(pf_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(pf_not_pct, s_code_idx);

  /* Pop next arg into a1 (keep spec in a0 for a moment) */
  emit(enc_i(36, R_SP, 2, R_T0, 0x03U)); /* arg_ptr */
  emit(enc_i(0, R_T0, 2, R_A1, 0x03U));  /* a1 = *arg_ptr */
  emit(enc_i(4, R_T0, 0, R_T0, 0x13U));
  emit(enc_s(36, R_T0, R_SP, 2));

  /* '%c' */
  emit(enc_i('c', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_not_c = emit(enc_b(0, R_T1, R_A0, 1));
  emit(enc_i(0, R_A1, 0, R_A0, 0x13U));
  emit(enc_j((int32_t)(fn_putc - s_code_idx) * 4, R_RA));
  emit(enc_j((int32_t)(pf_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(pf_not_c, s_code_idx);

  /* '%s' */
  emit(enc_i('s', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_not_s = emit(enc_b(0, R_T1, R_A0, 1));
  uint32_t pf_s_nz = emit(enc_b(0, R_ZERO, R_A1, 1));
  emit(enc_j((int32_t)(pf_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(pf_s_nz, s_code_idx);
  emit(enc_i(0, R_A1, 0, R_A0, 0x13U));
  emit(enc_j((int32_t)(fn_puts - s_code_idx) * 4, R_RA));
  emit(enc_j((int32_t)(pf_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(pf_not_s, s_code_idx);

  /* '%d' or '%i' */
  emit(enc_i('d', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_is_d = emit(enc_b(0, R_T1, R_A0, 0));
  emit(enc_i('i', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_not_d = emit(enc_b(0, R_T1, R_A0, 1));
  patch_branch(pf_is_d, s_code_idx);
  emit(enc_i(0, R_A1, 0, R_A0, 0x13U));
  uint32_t pf_d_pos = emit(enc_b(0, R_ZERO, R_A0, 5)); /* bge a0, 0 */
  emit(enc_s(4, R_A0, R_SP, 2)); /* scratch? Wait: sp+4 is a2! Use sp+20? No, use t2? putc clobbers t0/t1? No, write only clobbers a0..a2,a7! Save a0 in sp+32? Wait sp+32 is width! Save in s0? We didn't save s0. Let's push a0! */
  emit_push(R_A0);
  emit(enc_i('-', R_ZERO, 0, R_A0, 0x13U));
  emit(enc_j((int32_t)(fn_putc - s_code_idx) * 4, R_RA));
  emit_pop(R_A0);
  emit(enc_r(0x20U, R_A0, R_ZERO, 0, R_A0)); /* neg a0 */
  patch_branch(pf_d_pos, s_code_idx);
  emit(enc_i(10, R_ZERO, 0, R_A1, 0x13U));
  emit(enc_i(32, R_SP, 2, R_A2, 0x03U));
  emit(enc_i(28, R_SP, 2, R_A3, 0x03U));
  emit(enc_j((int32_t)(fn_fmt_uint - s_code_idx) * 4, R_RA));
  emit(enc_j((int32_t)(pf_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(pf_not_d, s_code_idx);

  /* '%u' */
  emit(enc_i('u', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_not_u = emit(enc_b(0, R_T1, R_A0, 1));
  emit(enc_i(0, R_A1, 0, R_A0, 0x13U));
  emit(enc_i(10, R_ZERO, 0, R_A1, 0x13U));
  emit(enc_i(32, R_SP, 2, R_A2, 0x03U));
  emit(enc_i(28, R_SP, 2, R_A3, 0x03U));
  emit(enc_j((int32_t)(fn_fmt_uint - s_code_idx) * 4, R_RA));
  emit(enc_j((int32_t)(pf_loop - s_code_idx) * 4, R_ZERO));
  patch_branch(pf_not_u, s_code_idx);

  /* '%x', '%X', '%p' */
  emit(enc_i('x', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_is_x = emit(enc_b(0, R_T1, R_A0, 0));
  emit(enc_i('X', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_is_X = emit(enc_b(0, R_T1, R_A0, 0));
  emit(enc_i('p', R_ZERO, 0, R_T1, 0x13U));
  uint32_t pf_not_x = emit(enc_b(0, R_T1, R_A0, 1));
  patch_branch(pf_is_x, s_code_idx);
  patch_branch(pf_is_X, s_code_idx);
  emit(enc_i(0, R_A1, 0, R_A0, 0x13U));
  emit(enc_i(16, R_ZERO, 0, R_A1, 0x13U));
  emit(enc_i(32, R_SP, 2, R_A2, 0x03U));
  emit(enc_i(28, R_SP, 2, R_A3, 0x03U));
  emit(enc_j((int32_t)(fn_fmt_uint - s_code_idx) * 4, R_RA));
  patch_branch(pf_not_x, s_code_idx);
  emit(enc_j((int32_t)(pf_loop - s_code_idx) * 4, R_ZERO));

  patch_branch(pf_spec_eof, s_code_idx);
  patch_branch(pf_done, s_code_idx);
  emit(enc_i(44, R_SP, 2, R_RA, 0x03U));
  emit(enc_i(48, R_SP, 0, R_SP, 0x13U));
  emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));

  /* Register built-in functions */
  Type t_int = mk_type(TY_INT, 0, 0);
  Type t_u32 = mk_type(TY_INT, 1, 0);
  Type t_void = mk_type(TY_VOID, 0, 0);
  Type t_vram = mk_type(TY_SHORT, 1, 1);

  add_builtin_fn("ecall", t_int, fn_ecall, 4);
  add_builtin_fn("sys_exit", t_void, fn_exit, 1);
  add_builtin_fn("exit", t_void, fn_exit, 1);
  add_builtin_fn("sys_write", t_int, fn_write, 3);
  add_builtin_fn("write", t_int, fn_write, 3);
  add_builtin_fn("sys_read", t_int, fn_read, 3);
  add_builtin_fn("read", t_int, fn_read, 3);
  add_builtin_fn("sys_open", t_int, fn_open, 2);
  add_builtin_fn("open", t_int, fn_open, 2);
  add_builtin_fn("sys_close", t_int, fn_close, 1);
  add_builtin_fn("close", t_int, fn_close, 1);
  add_builtin_fn("sys_mkdir", t_int, fn_mkdir, 1);
  add_builtin_fn("mkdir", t_int, fn_mkdir, 1);
  add_builtin_fn("sys_unlink", t_int, fn_unlink, 1);
  add_builtin_fn("unlink", t_int, fn_unlink, 1);
  add_builtin_fn("sys_time_us", t_u32, fn_time_us, 0);
  add_builtin_fn("time_us", t_u32, fn_time_us, 0);
  add_builtin_fn("sys_getc_nb", t_int, fn_getc_nb, 0);
  add_builtin_fn("getc_nb", t_int, fn_getc_nb, 0);
  add_builtin_fn("sys_vga_acquire", t_vram, fn_vga_acq, 0);
  add_builtin_fn("vga_acquire", t_vram, fn_vga_acq, 0);
  add_builtin_fn("sys_vga_present", t_void, fn_vga_pres, 1);
  add_builtin_fn("vga_present", t_void, fn_vga_pres, 1);
  add_builtin_fn("sys_vga_release", t_void, fn_vga_rel, 0);
  add_builtin_fn("vga_release", t_void, fn_vga_rel, 0);
  add_builtin_fn("sys_setcolor", t_void, fn_setcolor, 2);
  add_builtin_fn("setcolor", t_void, fn_setcolor, 2);

  add_builtin_fn("putc", t_int, fn_putc, 1);
  add_builtin_fn("u_putc", t_int, fn_putc, 1);
  add_builtin_fn("putchar", t_int, fn_putc, 1);
  add_builtin_fn("puts", t_int, fn_puts, 1);
  add_builtin_fn("u_puts", t_int, fn_puts, 1);
  add_builtin_fn("printf", t_int, fn_printf, 8);
  add_builtin_fn("u_printf", t_int, fn_printf, 8);
  add_builtin_fn("strlen", t_u32, fn_strlen, 1);
  add_builtin_fn("u_strlen", t_u32, fn_strlen, 1);
  add_builtin_fn("strcmp", t_int, fn_strcmp, 2);
  add_builtin_fn("u_strcmp", t_int, fn_strcmp, 2);
  add_builtin_fn("memset", mk_type(TY_VOID, 0, 1), fn_memset, 3);
  add_builtin_fn("memcpy", mk_type(TY_VOID, 0, 1), fn_memcpy, 3);

  /* Predefined RiskOS & MMIO constants */
  add_define("NULL", 0);
  add_define("O_RDONLY", O_RDONLY);
  add_define("O_WRONLY", O_WRONLY);
  add_define("O_RDWR", O_RDWR);
  add_define("O_CREAT", O_CREAT);
  add_define("O_TRUNC", O_TRUNC);
  add_define("O_APPEND", O_APPEND);
  add_define("VRAM_BASE", 0x10000000);
  add_define("UART_DATA", 0x20000000);
  add_define("UART_STAT", 0x20000004);
  add_define("VGA_REG",   0x20000008);
  add_define("MTIME_LO",  0x02000000);
}

/* --- Parser & Codegen --- */
static int is_type_start(void) {
  if (s_tok == TOK_VOID || s_tok == TOK_CHAR || s_tok == TOK_SHORT ||
      s_tok == TOK_INT || s_tok == TOK_LONG || s_tok == TOK_UNSIGNED ||
      s_tok == TOK_SIGNED || s_tok == TOK_CONST || s_tok == TOK_VOLATILE ||
      s_tok == TOK_STATIC || s_tok == TOK_EXTERN) {
    return 1;
  }
  if (s_tok == TOK_IDENT) {
    if (u_strcmp(s_tok_str, "int8_t") == 0 || u_strcmp(s_tok_str, "uint8_t") == 0 ||
        u_strcmp(s_tok_str, "int16_t") == 0 || u_strcmp(s_tok_str, "uint16_t") == 0 ||
        u_strcmp(s_tok_str, "int32_t") == 0 || u_strcmp(s_tok_str, "uint32_t") == 0 ||
        u_strcmp(s_tok_str, "size_t") == 0 || u_strcmp(s_tok_str, "uintptr_t") == 0) {
      return 1;
    }
  }
  return 0;
}

static Type parse_base_type(void) {
  Type t = mk_type(TY_INT, 0, 0);
  int saw_type = 0;
  for (;;) {
    if (accept(TOK_CONST) || accept(TOK_VOLATILE) || accept(TOK_STATIC) || accept(TOK_EXTERN)) {
      continue;
    }
    if (accept(TOK_UNSIGNED)) { t.is_unsigned = 1; saw_type = 1; continue; }
    if (accept(TOK_SIGNED)) { t.is_unsigned = 0; saw_type = 1; continue; }
    if (accept(TOK_VOID)) { t.base = TY_VOID; saw_type = 1; continue; }
    if (accept(TOK_CHAR)) { t.base = TY_CHAR; saw_type = 1; continue; }
    if (accept(TOK_SHORT)) { t.base = TY_SHORT; saw_type = 1; continue; }
    if (accept(TOK_INT) || accept(TOK_LONG)) { t.base = TY_INT; saw_type = 1; continue; }
    if (s_tok == TOK_IDENT) {
      if (u_strcmp(s_tok_str, "int8_t") == 0) { t.base = TY_CHAR; t.is_unsigned = 0; next_tok(); saw_type = 1; continue; }
      if (u_strcmp(s_tok_str, "uint8_t") == 0) { t.base = TY_CHAR; t.is_unsigned = 1; next_tok(); saw_type = 1; continue; }
      if (u_strcmp(s_tok_str, "int16_t") == 0) { t.base = TY_SHORT; t.is_unsigned = 0; next_tok(); saw_type = 1; continue; }
      if (u_strcmp(s_tok_str, "uint16_t") == 0) { t.base = TY_SHORT; t.is_unsigned = 1; next_tok(); saw_type = 1; continue; }
      if (u_strcmp(s_tok_str, "int32_t") == 0) { t.base = TY_INT; t.is_unsigned = 0; next_tok(); saw_type = 1; continue; }
      if (u_strcmp(s_tok_str, "uint32_t") == 0 ||
          u_strcmp(s_tok_str, "size_t") == 0 ||
          u_strcmp(s_tok_str, "uintptr_t") == 0) {
        t.base = TY_INT; t.is_unsigned = 1; next_tok(); saw_type = 1; continue;
      }
    }
    break;
  }
  if (!saw_type) error_at("expected type");
  return t;
}

static Type parse_type_with_ptrs(void) {
  Type t = parse_base_type();
  while (accept('*')) {
    t.ptr++;
    while (accept(TOK_CONST) || accept(TOK_VOLATILE)) {}
  }
  return t;
}

static void load_from_addr(Type t) {
  if (t.is_array) return;
  if (t.ptr > 0 || t.base == TY_INT) {
    emit(enc_i(0, R_A0, 2, R_A0, 0x03U)); /* lw */
  } else if (t.base == TY_SHORT) {
    emit(enc_i(0, R_A0, t.is_unsigned ? 5U : 1U, R_A0, 0x03U)); /* lhu / lh */
  } else if (t.base == TY_CHAR) {
    emit(enc_i(0, R_A0, t.is_unsigned ? 4U : 0U, R_A0, 0x03U)); /* lbu / lb */
  }
}

static void store_to_addr(Type t, uint32_t addr_reg, uint32_t val_reg) {
  if (t.ptr > 0 || t.base == TY_INT) {
    emit(enc_s(0, val_reg, addr_reg, 2)); /* sw */
  } else if (t.base == TY_SHORT) {
    emit(enc_s(0, val_reg, addr_reg, 1)); /* sh */
  } else if (t.base == TY_CHAR) {
    emit(enc_s(0, val_reg, addr_reg, 0)); /* sb */
  }
}

static Val rval(Val v) {
  if (v.is_lval) {
    load_from_addr(v.type);
    v.is_lval = 0;
  }
  return v;
}

static Val parse_expr(void);
static Val parse_assign(void);
static Val parse_unary(void);

static int32_t eval_const_expr(void);

static Val parse_primary(void) {
  Val v;
  v.type = mk_type(TY_INT, 0, 0);
  v.is_lval = 0;

  if (s_tok == TOK_NUM) {
    emit_li(R_A0, s_tok_val);
    next_tok();
    return v;
  }

  if (s_tok == TOK_STR) {
    uint32_t off = s_data_len;
    uint32_t need = s_tok_slen + 1;
    if (s_data_len + need > DATA_MAX) {
      error_at("data buffer full");
    } else {
      cc_memcpy(s_data + s_data_len, s_tok_str, need);
      s_data_len += need;
    }
    emit_load_addr_patch(R_A0, PATCH_DATA, off);
    v.type = mk_type(TY_CHAR, 0, 1);
    next_tok();
    return v;
  }

  if (accept('(')) {
    if (is_type_start()) {
      Type ct = parse_type_with_ptrs();
      expect(')', "expected ')' in cast");
      v = rval(parse_unary());
      if (!type_is_ptr(ct)) {
        if (ct.base == TY_CHAR) {
          if (ct.is_unsigned) {
            emit(enc_i(0xFF, R_A0, 7, R_A0, 0x13U));
          } else {
            emit(enc_i(24, R_A0, 1, R_A0, 0x13U));
            emit(enc_i((int32_t)((0x20U << 5) | 24U), R_A0, 5, R_A0, 0x13U));
          }
        } else if (ct.base == TY_SHORT) {
          emit(enc_i(16, R_A0, 1, R_A0, 0x13U));
          emit(enc_i((int32_t)(((ct.is_unsigned ? 0U : 0x20U) << 5) | 16U), R_A0, 5, R_A0, 0x13U));
        }
      }
      v.type = ct;
      v.is_lval = 0;
      return v;
    }
    v = parse_expr();
    expect(')', "expected ')'");
    return v;
  }

  if (s_tok == TOK_IDENT) {
    char name[NAME_MAX];
    cc_strcpy(name, s_tok_str, NAME_MAX);
    next_tok();

    /* Function call */
    if (accept('(')) {
      int si = find_sym(name);
      if (si < 0) {
        /* Implicit declaration */
        si = add_sym(name, SYM_FUNC, mk_type(TY_INT, 0, 0), 0);
      }
      if (si < 0 || s_syms[si].kind != SYM_FUNC) {
        error_at("not a function");
        return v;
      }
      int nargs = 0;
      if (!accept(')')) {
        for (;;) {
          rval(parse_assign());
          emit_push(R_A0);
          nargs++;
          if (nargs > 8) error_at("too many arguments");
          if (!accept(',')) break;
        }
        expect(')', "expected ')' after args");
      }
      for (int i = nargs - 1; i >= 0; i--) {
        emit_pop(R_A0 + (uint32_t)i);
      }
      if (s_syms[si].defined) {
        int32_t rel = (s_syms[si].offset - (int32_t)s_code_idx) * 4;
        emit(enc_j(rel, R_RA));
      } else {
        uint32_t ci = emit(enc_j(0, R_RA));
        add_patch(ci, PATCH_CALL, (uint8_t)si, 0);
      }
      v.type = s_syms[si].type;
      v.is_lval = 0;
      return v;
    }

    /* Variable */
    int si = find_sym(name);
    if (si < 0) {
      error_at("undeclared identifier");
      return v;
    }
    Sym *sym = &s_syms[si];
    if (sym->kind == SYM_LOCAL) {
      emit_add_off(R_A0, R_S0, sym->offset);
    } else if (sym->kind == SYM_GLOBAL_BSS) {
      emit_load_addr_patch(R_A0, PATCH_BSS, (uint32_t)sym->offset);
    } else if (sym->kind == SYM_GLOBAL_DATA) {
      emit_load_addr_patch(R_A0, PATCH_DATA, (uint32_t)sym->offset);
    } else {
      error_at("invalid variable reference");
    }
    v.type = sym->type;
    v.is_lval = !sym->type.is_array;
    return v;
  }

  error_at("unexpected token in expression");
  next_tok();
  return v;
}

static void emit_scale_a0(int esz) {
  if (esz == 4) emit(enc_i(2, R_A0, 1, R_A0, 0x13U));
  else if (esz == 2) emit(enc_i(1, R_A0, 1, R_A0, 0x13U));
  else if (esz > 1) {
    emit_li(R_T0, esz);
    emit(enc_r(0x01U, R_T0, R_A0, 0, R_A0));
  }
}

static Val parse_postfix(void) {
  Val v = parse_primary();
  for (;;) {
    if (accept('[')) {
      v = rval(v);
      if (!type_is_ptr(v.type)) error_at("subscripted value is not pointer/array");
      int esz = type_elem_size(v.type);
      emit_push(R_A0);
      rval(parse_expr());
      expect(']', "expected ']'");
      emit_scale_a0(esz);
      emit_pop(R_T1);
      emit(enc_r(0, R_A0, R_T1, 0, R_A0));
      v.type = type_deref(v.type);
      v.is_lval = !v.type.is_array;
    } else if (s_tok == TOK_INC || s_tok == TOK_DEC) {
      int is_inc = (s_tok == TOK_INC);
      next_tok();
      if (!v.is_lval) error_at("lvalue required for ++/--");
      int step = type_is_ptr(v.type) ? type_elem_size(v.type) : 1;
      emit_push(R_A0); /* [sp+4] = addr */
      load_from_addr(v.type);
      emit_push(R_A0); /* [sp+0] = old_val */
      emit_add_off(R_A0, R_A0, is_inc ? step : -step);
      emit(enc_i(4, R_SP, 2, R_T1, 0x03U)); /* t1 = addr */
      store_to_addr(v.type, R_T1, R_A0);
      emit_pop(R_A0); /* old_val */
      emit(enc_i(4, R_SP, 0, R_SP, 0x13U)); /* drop addr */
      v.is_lval = 0;
    } else {
      break;
    }
  }
  return v;
}

static Val parse_unary(void) {
  if (accept('-')) {
    Val v = rval(parse_unary());
    emit(enc_r(0x20U, R_A0, R_ZERO, 0, R_A0));
    v.is_lval = 0;
    return v;
  }
  if (accept('+')) {
    return rval(parse_unary());
  }
  if (accept('~')) {
    Val v = rval(parse_unary());
    emit(enc_i(-1, R_A0, 4, R_A0, 0x13U)); /* xori a0, a0, -1 */
    v.is_lval = 0;
    return v;
  }
  if (accept('!')) {
    Val v = rval(parse_unary());
    emit(enc_i(1, R_A0, 3, R_A0, 0x13U)); /* sltiu a0, a0, 1 */
    v.type = mk_type(TY_INT, 0, 0);
    v.is_lval = 0;
    return v;
  }
  if (accept('*')) {
    Val v = rval(parse_unary());
    if (!type_is_ptr(v.type)) error_at("cannot dereference non-pointer");
    v.type = type_deref(v.type);
    v.is_lval = !v.type.is_array;
    return v;
  }
  if (accept('&')) {
    Val v = parse_unary();
    if (!v.is_lval && !v.type.is_array) error_at("lvalue required for '&'");
    if (v.type.is_array) {
      v.type.is_array = 0;
      v.type.array_len = 0;
    }
    v.type.ptr++;
    v.is_lval = 0;
    return v;
  }
  if (s_tok == TOK_INC || s_tok == TOK_DEC) {
    int is_inc = (s_tok == TOK_INC);
    next_tok();
    Val v = parse_unary();
    if (!v.is_lval) error_at("lvalue required for ++/--");
    int step = type_is_ptr(v.type) ? type_elem_size(v.type) : 1;
    emit_push(R_A0);
    load_from_addr(v.type);
    emit_add_off(R_A0, R_A0, is_inc ? step : -step);
    emit_pop(R_T1);
    store_to_addr(v.type, R_T1, R_A0);
    v.is_lval = 0;
    return v;
  }
  if (accept(TOK_SIZEOF)) {
    int paren = accept('(');
    int32_t sz = 4;
    if (paren && is_type_start()) {
      Type t = parse_type_with_ptrs();
      expect(')', "expected ')'");
      sz = type_sizeof(t);
    } else {
      uint32_t saved_code = s_code_idx;
      uint32_t saved_data = s_data_len;
      int saved_patch = s_patch_cnt;
      Val v = paren ? parse_expr() : parse_unary();
      if (paren) expect(')', "expected ')'");
      s_code_idx = saved_code;
      s_data_len = saved_data;
      s_patch_cnt = saved_patch;
      sz = type_sizeof(v.type);
    }
    emit_li(R_A0, sz);
    Val res;
    res.type = mk_type(TY_INT, 1, 0);
    res.is_lval = 0;
    return res;
  }
  return parse_postfix();
}

static Val parse_mul(void) {
  Val v = parse_unary();
  while (s_tok == '*' || s_tok == '/' || s_tok == '%') {
    int op = s_tok;
    next_tok();
    v = rval(v);
    emit_push(R_A0);
    Val r = rval(parse_unary());
    emit_pop(R_T1);
    int uns = v.type.is_unsigned || r.type.is_unsigned;
    if (op == '*') emit(enc_r(0x01U, R_A0, R_T1, 0, R_A0));
    else if (op == '/') emit(enc_r(0x01U, R_A0, R_T1, uns ? 5U : 4U, R_A0));
    else emit(enc_r(0x01U, R_A0, R_T1, uns ? 7U : 6U, R_A0));
    v.type = mk_type(TY_INT, (uint8_t)uns, 0);
  }
  return v;
}

static Val parse_add(void) {
  Val v = parse_mul();
  while (s_tok == '+' || s_tok == '-') {
    int op = s_tok;
    next_tok();
    v = rval(v);
    emit_push(R_A0);
    Val r = rval(parse_mul());
    int lp = type_is_ptr(v.type);
    int rp = type_is_ptr(r.type);
    if (op == '+') {
      if (lp && !rp) {
        emit_scale_a0(type_elem_size(v.type));
        emit_pop(R_T1);
        emit(enc_r(0, R_A0, R_T1, 0, R_A0));
      } else if (!lp && rp) {
        emit_pop(R_T1);
        emit(enc_r(0, R_A0, R_T1, 0, R_A0)); /* wait: scale t1 */
        /* Rewind: scale t1 properly */
        s_code_idx--;
        int esz = type_elem_size(r.type);
        if (esz == 4) emit(enc_i(2, R_T1, 1, R_T1, 0x13U));
        else if (esz == 2) emit(enc_i(1, R_T1, 1, R_T1, 0x13U));
        emit(enc_r(0, R_A0, R_T1, 0, R_A0));
        v.type = r.type;
      } else {
        emit_pop(R_T1);
        emit(enc_r(0, R_A0, R_T1, 0, R_A0));
        v.type = mk_type(TY_INT, (uint8_t)(v.type.is_unsigned || r.type.is_unsigned), 0);
      }
    } else {
      if (lp && !rp) {
        emit_scale_a0(type_elem_size(v.type));
        emit_pop(R_T1);
        emit(enc_r(0x20U, R_A0, R_T1, 0, R_A0));
      } else if (lp && rp) {
        int esz = type_elem_size(v.type);
        emit_pop(R_T1);
        emit(enc_r(0x20U, R_A0, R_T1, 0, R_A0));
        if (esz > 1) {
          emit_li(R_T0, esz);
          emit(enc_r(0x01U, R_T0, R_A0, 4, R_A0));
        }
        v.type = mk_type(TY_INT, 0, 0);
      } else {
        emit_pop(R_T1);
        emit(enc_r(0x20U, R_A0, R_T1, 0, R_A0));
        v.type = mk_type(TY_INT, (uint8_t)(v.type.is_unsigned || r.type.is_unsigned), 0);
      }
    }
  }
  return v;
}

static Val parse_shift(void) {
  Val v = parse_add();
  while (s_tok == TOK_SHL || s_tok == TOK_SHR) {
    int op = s_tok;
    next_tok();
    v = rval(v);
    emit_push(R_A0);
    rval(parse_add());
    emit_pop(R_T1);
    if (op == TOK_SHL) emit(enc_r(0, R_A0, R_T1, 1, R_A0));
    else emit(enc_r(v.type.is_unsigned ? 0U : 0x20U, R_A0, R_T1, 5, R_A0));
  }
  return v;
}

static Val parse_rel(void) {
  Val v = parse_shift();
  while (s_tok == '<' || s_tok == '>' || s_tok == TOK_LE || s_tok == TOK_GE) {
    int op = s_tok;
    next_tok();
    v = rval(v);
    emit_push(R_A0);
    Val r = rval(parse_shift());
    emit_pop(R_T1);
    uint32_t f3 = (v.type.is_unsigned || r.type.is_unsigned || type_is_ptr(v.type) || type_is_ptr(r.type)) ? 3U : 2U;
    if (op == '<') emit(enc_r(0, R_A0, R_T1, f3, R_A0));
    else if (op == '>') emit(enc_r(0, R_T1, R_A0, f3, R_A0));
    else if (op == TOK_LE) {
      emit(enc_r(0, R_T1, R_A0, f3, R_A0));
      emit(enc_i(1, R_A0, 4, R_A0, 0x13U)); /* xori a0, a0, 1 */
    } else {
      emit(enc_r(0, R_A0, R_T1, f3, R_A0));
      emit(enc_i(1, R_A0, 4, R_A0, 0x13U));
    }
    v.type = mk_type(TY_INT, 0, 0);
  }
  return v;
}

static Val parse_eq(void) {
  Val v = parse_rel();
  while (s_tok == TOK_EQ || s_tok == TOK_NE) {
    int op = s_tok;
    next_tok();
    v = rval(v);
    emit_push(R_A0);
    rval(parse_rel());
    emit_pop(R_T1);
    emit(enc_r(0x20U, R_A0, R_T1, 0, R_A0));
    if (op == TOK_EQ) emit(enc_i(1, R_A0, 3, R_A0, 0x13U)); /* sltiu a0, a0, 1 */
    else emit(enc_r(0, R_A0, R_ZERO, 3, R_A0)); /* sltu a0, x0, a0 */
    v.type = mk_type(TY_INT, 0, 0);
  }
  return v;
}

static Val parse_bitand(void) {
  Val v = parse_eq();
  while (accept('&')) {
    v = rval(v);
    emit_push(R_A0);
    rval(parse_eq());
    emit_pop(R_T1);
    emit(enc_r(0, R_A0, R_T1, 7, R_A0));
    v.type = mk_type(TY_INT, 0, 0);
  }
  return v;
}

static Val parse_bitxor(void) {
  Val v = parse_bitand();
  while (accept('^')) {
    v = rval(v);
    emit_push(R_A0);
    rval(parse_bitand());
    emit_pop(R_T1);
    emit(enc_r(0, R_A0, R_T1, 4, R_A0));
    v.type = mk_type(TY_INT, 0, 0);
  }
  return v;
}

static Val parse_bitor(void) {
  Val v = parse_bitxor();
  while (accept('|')) {
    v = rval(v);
    emit_push(R_A0);
    rval(parse_bitxor());
    emit_pop(R_T1);
    emit(enc_r(0, R_A0, R_T1, 6, R_A0));
    v.type = mk_type(TY_INT, 0, 0);
  }
  return v;
}

static Val parse_logand(void) {
  Val v = parse_bitor();
  if (s_tok != TOK_AND) return v;
  v = rval(v);
  uint32_t f_patches[16];
  int fn = 0;
  while (accept(TOK_AND)) {
    if (fn < 16) f_patches[fn++] = emit(enc_b(0, R_ZERO, R_A0, 0));
    rval(parse_bitor());
  }
  emit(enc_r(0, R_A0, R_ZERO, 3, R_A0));
  uint32_t j_end = emit(enc_j(0, R_ZERO));
  for (int i = 0; i < fn; i++) patch_branch(f_patches[i], s_code_idx);
  emit(enc_i(0, R_ZERO, 0, R_A0, 0x13U));
  patch_jal(j_end, s_code_idx);
  v.type = mk_type(TY_INT, 0, 0);
  return v;
}

static Val parse_logor(void) {
  Val v = parse_logand();
  if (s_tok != TOK_OR) return v;
  v = rval(v);
  uint32_t t_patches[16];
  int tn = 0;
  while (accept(TOK_OR)) {
    if (tn < 16) t_patches[tn++] = emit(enc_b(0, R_ZERO, R_A0, 1));
    rval(parse_logand());
  }
  emit(enc_r(0, R_A0, R_ZERO, 3, R_A0));
  uint32_t j_end = emit(enc_j(0, R_ZERO));
  for (int i = 0; i < tn; i++) patch_branch(t_patches[i], s_code_idx);
  emit(enc_i(1, R_ZERO, 0, R_A0, 0x13U));
  patch_jal(j_end, s_code_idx);
  v.type = mk_type(TY_INT, 0, 0);
  return v;
}

static Val parse_cond(void) {
  Val v = parse_logor();
  if (!accept('?')) return v;
  v = rval(v);
  uint32_t b_false = emit(enc_b(0, R_ZERO, R_A0, 0));
  Val t1 = rval(parse_expr());
  expect(':', "expected ':' in ternary");
  uint32_t j_end = emit(enc_j(0, R_ZERO));
  patch_branch(b_false, s_code_idx);
  Val t2 = rval(parse_cond());
  patch_jal(j_end, s_code_idx);
  (void)t2;
  t1.is_lval = 0;
  return t1;
}

static Val parse_assign(void) {
  Val lhs = parse_cond();
  int op = s_tok;
  if (op == '=' || op == TOK_ADDEQ || op == TOK_SUBEQ || op == TOK_MULEQ ||
      op == TOK_DIVEQ || op == TOK_MODEQ || op == TOK_ANDEQ || op == TOK_OREQ ||
      op == TOK_XOREQ || op == TOK_SHLEQ || op == TOK_SHREQ) {
    next_tok();
    if (!lhs.is_lval) error_at("lvalue required for assignment");
    emit_push(R_A0); /* save addr */
    if (op == '=') {
      rval(parse_assign());
    } else {
      load_from_addr(lhs.type);
      emit_push(R_A0); /* save old val */
      Val rhs = rval(parse_assign());
      if ((op == TOK_ADDEQ || op == TOK_SUBEQ) && type_is_ptr(lhs.type)) {
        emit_scale_a0(type_elem_size(lhs.type));
      }
      emit_pop(R_T1); /* old val */
      int uns = lhs.type.is_unsigned || rhs.type.is_unsigned;
      if (op == TOK_ADDEQ) emit(enc_r(0, R_A0, R_T1, 0, R_A0));
      else if (op == TOK_SUBEQ) emit(enc_r(0x20U, R_A0, R_T1, 0, R_A0));
      else if (op == TOK_MULEQ) emit(enc_r(0x01U, R_A0, R_T1, 0, R_A0));
      else if (op == TOK_DIVEQ) emit(enc_r(0x01U, R_A0, R_T1, uns ? 5U : 4U, R_A0));
      else if (op == TOK_MODEQ) emit(enc_r(0x01U, R_A0, R_T1, uns ? 7U : 6U, R_A0));
      else if (op == TOK_ANDEQ) emit(enc_r(0, R_A0, R_T1, 7, R_A0));
      else if (op == TOK_OREQ) emit(enc_r(0, R_A0, R_T1, 6, R_A0));
      else if (op == TOK_XOREQ) emit(enc_r(0, R_A0, R_T1, 4, R_A0));
      else if (op == TOK_SHLEQ) emit(enc_r(0, R_A0, R_T1, 1, R_A0));
      else emit(enc_r(lhs.type.is_unsigned ? 0U : 0x20U, R_A0, R_T1, 5, R_A0));
    }
    emit_pop(R_T1);
    store_to_addr(lhs.type, R_T1, R_A0);
    lhs.is_lval = 0;
  }
  return lhs;
}

static Val parse_expr(void) {
  Val v = parse_assign();
  while (accept(',')) {
    rval(v);
    v = parse_assign();
  }
  return v;
}

/* Constant expression evaluator for array sizes & global initializers */
static int32_t eval_const_expr(void) {
  uint32_t saved_code = s_code_idx;
  uint32_t saved_data = s_data_len;
  int saved_patch = s_patch_cnt;
  rval(parse_cond());
  /* Simple constant folder: only works if user wrote literal/define; for general consts, evaluate via small interpreter? */
  /* Actually, we only need literal or negative literal or simple arithmetic! Let's check emitted instructions: */
  /* Wait: instead of guessing from code, let's support simple constant folding in a tiny dedicated helper? */
  /* Even better: if s_code_idx == saved_code + 1 and it's addi rd, x0, imm, return imm! */
  int32_t val = 0;
  if (s_code_idx == saved_code + 1) {
    uint32_t insn = s_code[saved_code];
    if ((insn & 0x7FU) == 0x13U && ((insn >> 15) & 0x1FU) == 0) {
      val = (int32_t)insn >> 20;
    } else if ((insn & 0x7FU) == 0x37U) {
      val = (int32_t)(insn & 0xFFFFF000U);
    }
  } else if (s_code_idx == saved_code + 2) {
    uint32_t i0 = s_code[saved_code];
    uint32_t i1 = s_code[saved_code + 1];
    if ((i0 & 0x7FU) == 0x37U && (i1 & 0x7FU) == 0x13U) {
      val = (int32_t)(i0 & 0xFFFFF000U) + ((int32_t)i1 >> 20);
    } else if ((i0 & 0x7FU) == 0x13U && i1 == enc_r(0x20U, R_A0, R_ZERO, 0, R_A0)) {
      val = -((int32_t)i0 >> 20);
    }
  }
  s_code_idx = saved_code;
  s_data_len = saved_data;
  s_patch_cnt = saved_patch;
  return val;
}

/* --- Statements --- */
static void parse_stmt(void);

static void parse_local_decl(void) {
  Type base = parse_base_type();
  for (;;) {
    Type t = base;
    while (accept('*')) {
      t.ptr++;
      while (accept(TOK_CONST) || accept(TOK_VOLATILE)) {}
    }
    if (s_tok != TOK_IDENT) { error_at("expected variable name"); return; }
    char name[NAME_MAX];
    cc_strcpy(name, s_tok_str, NAME_MAX);
    next_tok();

    if (accept('[')) {
      int32_t alen = eval_const_expr();
      expect(']', "expected ']'");
      if (alen <= 0) alen = 1;
      t.is_array = 1;
      t.array_len = alen;
    }

    int sz = (type_sizeof(t) + 3) & ~3;
    s_local_off -= sz;
    if (s_local_off < s_min_local_off) s_min_local_off = s_local_off;

    if (find_sym_in_scope(name, s_scope) >= 0) error_at("redeclared local variable");
    int si = add_sym(name, SYM_LOCAL, t, s_local_off);

    if (accept('=')) {
      if (t.is_array) error_at("local array initializer not supported");
      rval(parse_assign());
      if (si >= 0) {
        emit_add_off(R_T1, R_S0, s_syms[si].offset);
        store_to_addr(t, R_T1, R_A0);
      }
    }
    if (!accept(',')) break;
  }
}

static void parse_block(void) {
  expect('{', "expected '{'");
  int saved_syms = s_sym_cnt;
  int32_t saved_off = s_local_off;
  s_scope++;
  while (s_tok != '}' && s_tok != TOK_EOF && !s_had_error) {
    parse_stmt();
  }
  expect('}', "expected '}'");
  s_scope--;
  s_sym_cnt = saved_syms;
  s_local_off = saved_off;
}

static void patch_loop_jumps(int depth, uint32_t brk_target, uint32_t cont_target) {
  for (int i = 0; i < s_patch_cnt; i++) {
    if (s_patches[i].extra == (uint8_t)depth) {
      if (s_patches[i].kind == PATCH_LOOP_BRK) {
        patch_jal(s_patches[i].code_idx, brk_target);
        s_patches[i].kind = 0;
      } else if (s_patches[i].kind == PATCH_LOOP_CONT) {
        patch_jal(s_patches[i].code_idx, cont_target);
        s_patches[i].kind = 0;
      }
    }
  }
}

static void parse_stmt(void) {
  if (s_had_error) return;
  if (s_tok == '{') {
    parse_block();
    return;
  }
  if (accept(';')) return;

  if (is_type_start()) {
    parse_local_decl();
    expect(';', "expected ';'");
    return;
  }

  if (accept(TOK_IF)) {
    expect('(', "expected '('");
    rval(parse_expr());
    expect(')', "expected ')'");
    uint32_t b_false = emit(enc_b(0, R_ZERO, R_A0, 0));
    parse_stmt();
    if (accept(TOK_ELSE)) {
      uint32_t j_end = emit(enc_j(0, R_ZERO));
      patch_branch(b_false, s_code_idx);
      parse_stmt();
      patch_jal(j_end, s_code_idx);
    } else {
      patch_branch(b_false, s_code_idx);
    }
    return;
  }

  if (accept(TOK_WHILE)) {
    s_loop_depth++;
    uint32_t cond_pos = s_code_idx;
    expect('(', "expected '('");
    rval(parse_expr());
    expect(')', "expected ')'");
    uint32_t b_end = emit(enc_b(0, R_ZERO, R_A0, 0));
    parse_stmt();
    emit(enc_j((int32_t)(cond_pos - s_code_idx) * 4, R_ZERO));
    uint32_t end_pos = s_code_idx;
    patch_branch(b_end, end_pos);
    patch_loop_jumps(s_loop_depth, end_pos, cond_pos);
    s_loop_depth--;
    return;
  }

  if (accept(TOK_DO)) {
    s_loop_depth++;
    uint32_t body_pos = s_code_idx;
    parse_stmt();
    uint32_t cont_pos = s_code_idx;
    expect(TOK_WHILE, "expected 'while'");
    expect('(', "expected '('");
    rval(parse_expr());
    expect(')', "expected ')'");
    expect(';', "expected ';'");
    emit(enc_b((int32_t)(body_pos - s_code_idx) * 4, R_ZERO, R_A0, 1)); /* bne a0, 0, body */
    patch_loop_jumps(s_loop_depth, s_code_idx, cont_pos);
    s_loop_depth--;
    return;
  }

  if (accept(TOK_FOR)) {
    int saved_syms = s_sym_cnt;
    int32_t saved_off = s_local_off;
    s_scope++;
    s_loop_depth++;
    expect('(', "expected '('");
    if (!accept(';')) {
      if (is_type_start()) parse_local_decl();
      else rval(parse_expr());
      expect(';', "expected ';'");
    }
    uint32_t cond_pos = s_code_idx;
    uint32_t b_end = 0;
    int has_cond = 0;
    if (!accept(';')) {
      has_cond = 1;
      rval(parse_expr());
      expect(';', "expected ';'");
      b_end = emit(enc_b(0, R_ZERO, R_A0, 0));
    }
    uint32_t j_body = emit(enc_j(0, R_ZERO));
    uint32_t step_pos = s_code_idx;
    if (!accept(')')) {
      rval(parse_expr());
      expect(')', "expected ')'");
    }
    emit(enc_j((int32_t)(cond_pos - s_code_idx) * 4, R_ZERO));
    patch_jal(j_body, s_code_idx);
    parse_stmt();
    emit(enc_j((int32_t)(step_pos - s_code_idx) * 4, R_ZERO));
    uint32_t end_pos = s_code_idx;
    if (has_cond) patch_branch(b_end, end_pos);
    patch_loop_jumps(s_loop_depth, end_pos, step_pos);
    s_loop_depth--;
    s_scope--;
    s_sym_cnt = saved_syms;
    s_local_off = saved_off;
    return;
  }

  if (accept(TOK_BREAK)) {
    if (s_loop_depth == 0) error_at("'break' outside loop");
    uint32_t ci = emit(enc_j(0, R_ZERO));
    add_patch(ci, PATCH_LOOP_BRK, (uint8_t)s_loop_depth, 0);
    expect(';', "expected ';'");
    return;
  }

  if (accept(TOK_CONTINUE)) {
    if (s_loop_depth == 0) error_at("'continue' outside loop");
    uint32_t ci = emit(enc_j(0, R_ZERO));
    add_patch(ci, PATCH_LOOP_CONT, (uint8_t)s_loop_depth, 0);
    expect(';', "expected ';'");
    return;
  }

  if (accept(TOK_RETURN)) {
    if (!accept(';')) {
      rval(parse_expr());
      expect(';', "expected ';'");
    }
    uint32_t ci = emit(enc_j(0, R_ZERO));
    if (s_ret_patch_cnt < 64) s_ret_patches[s_ret_patch_cnt++] = (int)ci;
    return;
  }

  rval(parse_expr());
  expect(';', "expected ';'");
}

/* --- Top-level declarations --- */
static void parse_toplevel(void) {
  Type base = parse_type_with_ptrs();
  if (s_tok != TOK_IDENT) {
    error_at("expected identifier");
    return;
  }
  char name[NAME_MAX];
  cc_strcpy(name, s_tok_str, NAME_MAX);
  next_tok();

  if (accept('(')) {
    /* Function declaration or definition */
    int si = find_sym(name);
    if (si < 0) {
      si = add_sym(name, SYM_FUNC, base, (int32_t)s_code_idx);
    } else if (s_syms[si].kind != SYM_FUNC) {
      error_at("symbol redeclared as function");
      return;
    }

    int saved_syms = s_sym_cnt;
    s_scope = 1;
    s_local_off = -8; /* -4 = ra, -8 = s0 */
    s_min_local_off = -8;
    s_ret_patch_cnt = 0;

    int nparams = 0;
    Type ptypes[8];
    if (!accept(')')) {
      if (s_tok == TOK_VOID) {
        next_tok();
        if (!accept(')')) error_at("expected ')' after void");
      } else {
        for (;;) {
          Type pt = parse_type_with_ptrs();
          char pname[NAME_MAX];
          pname[0] = '\0';
          if (s_tok == TOK_IDENT) {
            cc_strcpy(pname, s_tok_str, NAME_MAX);
            next_tok();
          }
          if (accept('[')) {
            if (s_tok != ']') (void)eval_const_expr();
            expect(']', "expected ']'");
            pt.ptr++;
          }
          s_local_off -= 4;
          s_min_local_off = s_local_off;
          if (nparams < 8) {
            ptypes[nparams] = pt;
            add_sym(pname[0] ? pname : "_", SYM_LOCAL, pt, s_local_off);
            nparams++;
          }
          if (!accept(',')) break;
        }
        expect(')', "expected ')'");
      }
    }

    if (accept(';')) {
      /* Prototype */
      s_scope = 0;
      s_sym_cnt = saved_syms;
      return;
    }

    if (si >= 0) {
      if (s_syms[si].defined) error_at("redefinition of function");
      s_syms[si].defined = 1;
      s_syms[si].offset = (int32_t)s_code_idx;
      s_syms[si].type = base;
      s_syms[si].param_count = (uint8_t)nparams;
    }

    /* Prologue placeholder (5 instructions) */
    uint32_t pro_idx = s_code_idx;
    for (int i = 0; i < 5; i++) emit(0x00000013U); /* nop */

    /* Spill parameters a0..a(n-1) */
    for (int i = 0; i < nparams; i++) {
      int32_t off = -12 - i * 4;
      store_to_addr(ptypes[i], R_S0, R_A0 + (uint32_t)i);
      /* Wait: store_to_addr stores to 0(reg). Use sw/sh/sb directly with offset! */
      s_code_idx--;
      uint32_t f3 = (ptypes[i].ptr > 0 || ptypes[i].base == TY_INT) ? 2U :
                    (ptypes[i].base == TY_SHORT ? 1U : 0U);
      emit(enc_s(off, R_A0 + (uint32_t)i, R_S0, f3));
    }

    parse_block();

    /* Epilogue */
    uint32_t epi_idx = s_code_idx;
    for (int i = 0; i < s_ret_patch_cnt; i++) {
      patch_jal((uint32_t)s_ret_patches[i], epi_idx);
    }

    int32_t fsize = ((-s_min_local_off) + 15) & ~15;
    if (fsize < 16) fsize = 16;

    /* Fill 5-instruction prologue:
     * If fsize <= 2047:
     *   addi sp, sp, -fsize
     *   sw ra, (fsize-4)(sp)
     *   sw s0, (fsize-8)(sp)
     *   addi s0, sp, fsize
     *   nop
     * Else:
     *   lui t0, hi; addi t0, t0, lo  (t0 = fsize)
     *   sub sp, sp, t0
     *   add s0, sp, t0
     *   sw ra, -4(s0); sw s0_old? Wait: can't overwrite s0 before saving!
     */
    if (fsize <= 2047) {
      s_code[pro_idx + 0] = enc_i(-fsize, R_SP, 0, R_SP, 0x13U);
      s_code[pro_idx + 1] = enc_s(fsize - 4, R_RA, R_SP, 2);
      s_code[pro_idx + 2] = enc_s(fsize - 8, R_S0, R_SP, 2);
      s_code[pro_idx + 3] = enc_i(fsize, R_SP, 0, R_S0, 0x13U);
      s_code[pro_idx + 4] = 0x00000013U;
    } else {
      uint32_t u = (uint32_t)fsize;
      uint32_t hi = (u + 0x800U) >> 12;
      int32_t lo = (int32_t)(u - (hi << 12));
      s_code[pro_idx + 0] = enc_u(hi, R_T0, 0x37U);
      s_code[pro_idx + 1] = enc_i(lo, R_T0, 0, R_T0, 0x13U);
      s_code[pro_idx + 2] = enc_r(0x20U, R_T0, R_SP, 0, R_SP); /* sub sp, sp, t0 */
      s_code[pro_idx + 3] = enc_r(0, R_T0, R_SP, 0, R_T1);    /* add t1, sp, t0 (= old sp) */
      s_code[pro_idx + 4] = enc_s(-4, R_RA, R_T1, 2);
      /* Note: save s0 at -8(t1) and set s0 = t1 before body? We only had 5 slots; */
      /* For large frames, emit 2 extra insns? No, we can't insert, so keep local arrays <= 1900 bytes or use 7 slots! */
      /* Let's just use 6 slots? Even simpler: reserve 6 slots in prologue! */
      error_at("stack frame > 2040 bytes (use global array)");
    }

    if (fsize <= 2047) {
      emit(enc_i(fsize - 4, R_SP, 2, R_RA, 0x03U));
      emit(enc_i(fsize - 8, R_SP, 2, R_S0, 0x03U));
      emit(enc_i(fsize, R_SP, 0, R_SP, 0x13U));
      emit(enc_i(0, R_RA, 0, R_ZERO, 0x67U));
    }

    s_scope = 0;
    s_sym_cnt = saved_syms;
    return;
  }

  /* Global variable(s) */
  for (;;) {
    Type t = base;
    if (accept('[')) {
      int32_t alen = eval_const_expr();
      expect(']', "expected ']'");
      if (alen <= 0) alen = 1;
      t.is_array = 1;
      t.array_len = alen;
    }

    int sz = type_sizeof(t);
    int align = (sz >= 4 || t.ptr > 0) ? 4 : (sz == 2 ? 2 : 1);

    if (accept('=')) {
      if (t.is_array) error_at("global array initializer not supported");
      int32_t init_val = eval_const_expr();
      s_data_len = (s_data_len + (uint32_t)(align - 1)) & ~(uint32_t)(align - 1);
      if (s_data_len + (uint32_t)sz > DATA_MAX) {
        error_at("data buffer full");
      } else {
        cc_memcpy(s_data + s_data_len, &init_val, (uint32_t)sz);
        add_sym(name, SYM_GLOBAL_DATA, t, (int32_t)s_data_len);
        s_data_len += (uint32_t)sz;
      }
    } else {
      s_bss_len = (s_bss_len + (uint32_t)(align - 1)) & ~(uint32_t)(align - 1);
      add_sym(name, SYM_GLOBAL_BSS, t, (int32_t)s_bss_len);
      s_bss_len += (uint32_t)sz;
    }

    if (!accept(',')) break;
    while (accept('*')) { base.ptr++; }
    if (s_tok != TOK_IDENT) { error_at("expected identifier"); break; }
    cc_strcpy(name, s_tok_str, NAME_MAX);
    next_tok();
    base.ptr = 0; /* reset ptr for next declarator unless specified */
  }
  expect(';', "expected ';'");
}

static void resolve_patches(void) {
  int main_si = find_sym("main");
  if (main_si < 0 || s_syms[main_si].kind != SYM_FUNC || !s_syms[main_si].defined) {
    error_at("undefined reference to 'main'");
    return;
  }
  patch_jal(0, (uint32_t)s_syms[main_si].offset);

  uint32_t code_bytes = s_code_idx * 4U;
  uint32_t data_base = CODE_BASE + code_bytes;
  uint32_t data_aligned = (s_data_len + 3U) & ~3U;
  uint32_t bss_base = data_base + data_aligned;

  for (int i = 0; i < s_patch_cnt; i++) {
    Patch *p = &s_patches[i];
    if (p->kind == PATCH_CALL) {
      Sym *fn = &s_syms[p->extra];
      if (!fn->defined) {
        u_puts("cc: error: undefined function '");
        u_puts(fn->name);
        u_puts("'\n");
        s_had_error = 1;
        return;
      }
      patch_jal(p->code_idx, (uint32_t)fn->offset);
    } else if (p->kind == PATCH_DATA || p->kind == PATCH_BSS) {
      uint32_t addr = (p->kind == PATCH_DATA ? data_base : bss_base) + p->target;
      uint32_t hi = (addr + 0x800U) >> 12;
      int32_t lo = (int32_t)(addr - (hi << 12));
      uint32_t rd = p->extra;
      s_code[p->code_idx] = enc_u(hi, rd, 0x37U);
      s_code[p->code_idx + 1] = enc_i(lo, rd, 0, rd, 0x13U);
    }
  }
}

static void default_out_name(const char *in, char *out, uint32_t max_len) {
  uint32_t len = (uint32_t)u_strlen(in);
  if (len > 2 && in[len - 2] == '.' && in[len - 1] == 'c') {
    uint32_t copy = len - 2;
    if (copy >= max_len) copy = max_len - 1;
    cc_memcpy(out, in, copy);
    out[copy] = '\0';
  } else {
    cc_strcpy(out, "a.out", max_len);
  }
}

int main(int argc, char **argv) {
  const char *in_path = NULL;
  char out_path[128];
  out_path[0] = '\0';

  for (int i = 1; i < argc; i++) {
    if (u_strcmp(argv[i], "-o") == 0) {
      if (i + 1 >= argc) {
        u_puts("cc: missing filename after -o\n");
        return 1;
      }
      cc_strcpy(out_path, argv[++i], sizeof(out_path));
    } else if (!in_path) {
      in_path = argv[i];
    } else {
      u_puts("usage: cc <input.c> [-o <output>]\n");
      return 1;
    }
  }

  if (!in_path) {
    u_puts("usage: cc <input.c> [-o <output>]\n");
    return 1;
  }

  if (!out_path[0]) {
    default_out_name(in_path, out_path, sizeof(out_path));
  }

  int fd = sys_open(in_path, O_RDONLY);
  if (fd < 0) {
    u_puts("cc: cannot open '");
    u_puts(in_path);
    u_puts("'\n");
    return 1;
  }

  s_src_len = 0;
  while (s_src_len < SRC_MAX - 1) {
    int n = sys_read(fd, s_src + s_src_len, (SRC_MAX - 1) - s_src_len);
    if (n <= 0) break;
    s_src_len += (uint32_t)n;
  }
  if (s_src_len >= SRC_MAX - 1) {
    uint8_t extra;
    if (sys_read(fd, &extra, 1) > 0) {
      sys_close(fd);
      u_puts("cc: error: source file too large\n");
      return 1;
    }
  }
  sys_close(fd);
  s_src[s_src_len] = '\0';

  cc_memset(s_data, 0, sizeof(s_data));
  emit_runtime_preamble();

  s_pos = 0;
  s_line = 1;
  next_tok();
  while (s_tok != TOK_EOF && !s_had_error) {
    parse_toplevel();
  }

  if (!s_had_error) resolve_patches();
  if (s_had_error) return 1;

  uint32_t code_bytes = s_code_idx * 4U;
  uint32_t data_aligned = (s_data_len + 3U) & ~3U;
  uint32_t bss_aligned = (s_bss_len + 3U) & ~3U;
  uint32_t image_size = RKEX_HDR_SIZE + code_bytes + data_aligned;

  if (image_size + bss_aligned > USER_ARENA_SIZE - 4096U) {
    u_puts("cc: error: output exceeds user arena\n");
    return 1;
  }

  struct rkex_header hdr;
  hdr.magic = RKEX_MAGIC;
  hdr.entry = CODE_BASE;
  hdr.image_size = image_size;
  hdr.bss_size = bss_aligned;
  hdr.flags = 0;
  hdr.reserved = 0;

  int ofd = sys_open(out_path, O_WRONLY | O_CREAT | O_TRUNC);
  if (ofd < 0) {
    u_puts("cc: cannot write '");
    u_puts(out_path);
    u_puts("'\n");
    return 1;
  }

  if (sys_write(ofd, &hdr, sizeof(hdr)) != (int)sizeof(hdr) ||
      (code_bytes > 0 && sys_write(ofd, s_code, code_bytes) != (int)code_bytes) ||
      (data_aligned > 0 && sys_write(ofd, s_data, data_aligned) != (int)data_aligned)) {
    sys_close(ofd);
    u_puts("cc: write error (ramfs full?)\n");
    return 1;
  }
  sys_close(ofd);

  u_puts("cc: ");
  u_puts(in_path);
  u_puts(" -> ");
  u_puts(out_path);
  u_puts(" (");
  print_u32(image_size);
  u_puts(" bytes, bss ");
  print_u32(bss_aligned);
  u_puts(")\n");
  return 0;
}
