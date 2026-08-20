/*
 * buf.c — 可增长字节缓冲（溢出安全）。
 * 用于 JSON 序列化与 HTTP body 构造。所有写入检查容量并设置溢出标志。
 */
#include "plugin.h"
#include "buf.h"

void buf_init(Buf *b, char *storage, size_t cap) {
    b->data = storage;
    b->cap = cap;
    b->len = 0;
    b->overflow = 0;
    if (storage && cap > 0) storage[0] = '\0';
}

void buf_append(Buf *b, const char *s, size_t n) {
    if (b->overflow) return;
    if (b->len + n + 1 > b->cap) {
        b->overflow = 1;
        return;
    }
    mem_cpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

void buf_puts(Buf *b, const char *s) {
    buf_append(b, s, str_len(s));
}

void buf_putc(Buf *b, char c) {
    if (b->overflow) return;
    if (b->len + 2 > b->cap) {
        b->overflow = 1;
        return;
    }
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

void buf_put_i64(Buf *b, int64_t v) {
    char tmp[24];
    size_t n = i64_to_str(v, tmp, sizeof(tmp));
    buf_append(b, tmp, n);
}

/* 追加一个 JSON 字符串（转义） */
void buf_put_json_str(Buf *b, const char *s) {
    buf_putc(b, '"');
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        switch (c) {
            case '"':  buf_puts(b, "\\\""); break;
            case '\\': buf_puts(b, "\\\\"); break;
            case '\b': buf_puts(b, "\\b"); break;
            case '\f': buf_puts(b, "\\f"); break;
            case '\n': buf_puts(b, "\\n"); break;
            case '\r': buf_puts(b, "\\r"); break;
            case '\t': buf_puts(b, "\\t"); break;
            default:
                if (c < 0x20) {
                    char esc[7];
                    esc[0] = '\\'; esc[1] = 'u'; esc[2] = '0'; esc[3] = '0';
                    static const char HEX[] = "0123456789abcdef";
                    esc[4] = HEX[(c >> 4) & 0xF];
                    esc[5] = HEX[c & 0xF];
                    esc[6] = '\0';
                    buf_puts(b, esc);
                } else {
                    /* 非 ASCII (UTF-8 字节) 原样透传 */
                    buf_putc(b, (char)c);
                }
        }
    }
    buf_putc(b, '"');
}

int buf_ok(const Buf *b) {
    return !b->overflow;
}
