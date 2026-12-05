#ifndef FMT_H
#define FMT_H

#include <stdint.h>

char *fmt_append_str(char *dst, const char *src);
char *fmt_append_u32(char *dst, uint32_t val);
char *fmt_append_u64(char *dst, uint64_t val);
char *fmt_append_u64_commas(char *dst, uint64_t val);
char *fmt_append_hex32(char *dst, uint32_t val);

void fmt_put_u32(uint32_t val);
void fmt_put_hex32(uint32_t val);

#endif /* FMT_H */
