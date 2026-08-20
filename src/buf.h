#ifndef DIAN115_BUF_H
#define DIAN115_BUF_H

#include "plugin.h"

typedef struct {
    char *data;
    size_t cap;
    size_t len;
    int overflow;
} Buf;

void buf_init(Buf *b, char *storage, size_t cap);
void buf_append(Buf *b, const char *s, size_t n);
void buf_puts(Buf *b, const char *s);
void buf_putc(Buf *b, char c);
void buf_put_i64(Buf *b, int64_t v);
void buf_put_json_str(Buf *b, const char *s);
int buf_ok(const Buf *b);

#endif /* DIAN115_BUF_H */
