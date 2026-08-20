/*
 * str.c — 零 libc 最小字符串/内存工具。
 * 全部手写，避免任何运行时依赖。UTF-8 只做字节级透传，不做转码。
 */
#include "plugin.h"

void *mem_cpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    /* 简单正向拷贝；内部互不重叠的调用是安全的 */
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void *mem_set(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    for (size_t i = 0; i < n; i++) d[i] = (unsigned char)c;
    return dst;
}

int mem_cmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    for (size_t i = 0; i < n; i++) {
        if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    }
    return 0;
}

size_t str_len(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

int str_cmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int str_ncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i];
        if (!a[i]) return 0;
    }
    return 0;
}

static unsigned char lower_ascii(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return (unsigned char)(c + 32);
    return c;
}

int str_ncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char x = lower_ascii((unsigned char)a[i]);
        unsigned char y = lower_ascii((unsigned char)b[i]);
        if (x != y) return (int)x - (int)y;
        if (!a[i]) return 0;
    }
    return 0;
}

char *str_find(const char *hay, const char *needle) {
    if (!*needle) return (char *)hay;
    size_t nl = str_len(needle);
    while (*hay) {
        if (str_ncmp(hay, needle, nl) == 0) return (char *)hay;
        hay++;
    }
    return NULL;
}

char *str_find_char(const char *s, char c) {
    while (*s) {
        if (*s == c) return (char *)s;
        s++;
    }
    return NULL;
}

size_t str_find_char_off(const char *s, size_t len, char c) {
    for (size_t i = 0; i < len; i++) {
        if (s[i] == c) return i;
    }
    return SIZE_MAX;
}

int str_starts_with(const char *s, const char *prefix) {
    size_t pl = str_len(prefix);
    return str_ncmp(s, prefix, pl) == 0;
}

int str_is_digits(const char *s) {
    if (!*s) return 0;
    while (*s) {
        if (*s < '0' || *s > '9') return 0;
        s++;
    }
    return 1;
}

int str_to_i64(const char *s, int64_t *out) {
    int64_t v = 0;
    int neg = 0;
    const char *p = s;
    if (*p == '-') { neg = 1; p++; }
    else if (*p == '+') { p++; }
    if (!*p) return 0;
    while (*p) {
        if (*p < '0' || *p > '9') return 0;
        int64_t digit = *p - '0';
        if (v > (INT64_MAX - digit) / 10) return 0;  /* overflow */
        v = v * 10 + digit;
        p++;
    }
    *out = neg ? -v : v;
    return 1;
}

int str_to_i32(const char *s, int32_t *out) {
    int64_t v;
    if (!str_to_i64(s, &v)) return 0;
    if (v < INT32_MIN || v > INT32_MAX) return 0;
    *out = (int32_t)v;
    return 1;
}

static int is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

void str_trim(char *s) {
    char *start = s;
    while (*start && is_space((unsigned char)*start)) start++;
    char *end = s + str_len(s);
    while (end > start && is_space((unsigned char)end[-1])) end--;
    /* 原地移动 */
    if (start != s) {
        size_t len = (size_t)(end - start);
        mem_cpy(s, start, len);
        s[len] = '\0';
    } else {
        *end = '\0';
    }
}

/* 安全字符: 字母数字 + - _ . ~ (与 JavaScript encodeURIComponent 的保留集一致) */
static int is_url_safe(unsigned char c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
        return 1;
    return c == '-' || c == '_' || c == '.' || c == '~';
}

static const char HEX_DIGITS[] = "0123456789ABCDEF";

void url_encode(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (const char *p = in; *p && o + 3 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (is_url_safe(c)) {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = HEX_DIGITS[(c >> 4) & 0xF];
            out[o++] = HEX_DIGITS[c & 0xF];
        }
    }
    out[o] = '\0';
}

/* 反转义 &amp; &lt; &gt; &quot; &#39; &apos; &nbsp; 及 &#DDDD; / &#xHHHH; */
static int append_utf8(unsigned char *dst, size_t cap, size_t *o, uint32_t cp) {
    if (cp < 0x80) {
        if (*o + 1 > cap) return 0;
        dst[(*o)++] = (unsigned char)cp;
    } else if (cp < 0x800) {
        if (*o + 2 > cap) return 0;
        dst[(*o)++] = (unsigned char)(0xC0 | (cp >> 6));
        dst[(*o)++] = (unsigned char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        if (*o + 3 > cap) return 0;
        dst[(*o)++] = (unsigned char)(0xE0 | (cp >> 12));
        dst[(*o)++] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        dst[(*o)++] = (unsigned char)(0x80 | (cp & 0x3F));
    } else {
        if (*o + 4 > cap) return 0;
        dst[(*o)++] = (unsigned char)(0xF0 | (cp >> 18));
        dst[(*o)++] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        dst[(*o)++] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        dst[(*o)++] = (unsigned char)(0x80 | (cp & 0x3F));
    }
    return 1;
}

static uint32_t hex_val(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0xFFFFFFFFu;
}

size_t xml_entity_unescape(const char *in, size_t in_len, char *dst, size_t dst_cap) {
    size_t o = 0;
    size_t i = 0;
    while (i < in_len && o < dst_cap) {
        if (in[i] == '&') {
            const char *end = str_find_char(in + i, ';');
            if (end && (size_t)(end - (in + i)) <= 8) {
                size_t e_len = (size_t)(end - (in + i)); /* 不含分号 */
                if (e_len == 3 && str_ncmp(in + i, "&lt", 3) == 0) {
                    dst[o++] = '<'; i = (size_t)(end - in) + 1; continue;
                }
                if (e_len == 3 && str_ncmp(in + i, "&gt", 3) == 0) {
                    dst[o++] = '>'; i = (size_t)(end - in) + 1; continue;
                }
                if (e_len == 4 && str_ncmp(in + i, "&amp", 4) == 0) {
                    dst[o++] = '&'; i = (size_t)(end - in) + 1; continue;
                }
                if (e_len == 4 && str_ncmp(in + i, "&apos", 4) == 0) {
                    dst[o++] = '\''; i = (size_t)(end - in) + 1; continue;
                }
                if (e_len == 4 && str_ncmp(in + i, "&#39", 4) == 0) {
                    dst[o++] = '\''; i = (size_t)(end - in) + 1; continue;
                }
                if (e_len == 5 && str_ncmp(in + i, "&quot", 5) == 0) {
                    dst[o++] = '"'; i = (size_t)(end - in) + 1; continue;
                }
                if (e_len == 5 && str_ncmp(in + i, "&nbsp", 5) == 0) {
                    dst[o++] = ' '; i = (size_t)(end - in) + 1; continue;
                }
                /* 数字实体 &#123; 或 &#x1F; */
                if (e_len >= 3 && in[i + 1] == '#') {
                    uint32_t cp = 0;
                    int ok = 0;
                    if (in[i + 2] == 'x' || in[i + 2] == 'X') {
                        cp = 0;
                        ok = 1;
                        for (size_t k = i + 3; k < (size_t)(end - in); k++) {
                            uint32_t h = hex_val((unsigned char)in[k]);
                            if (h == 0xFFFFFFFFu) { ok = 0; break; }
                            if (cp > 0x10FFFF / 16) { ok = 0; break; }
                            cp = cp * 16 + h;
                        }
                        if (ok && cp >= 0x80) { /* 需要转 UTF-8 */ }
                    } else {
                        cp = 0;
                        ok = 1;
                        for (size_t k = i + 2; k < (size_t)(end - in); k++) {
                            if (in[k] < '0' || in[k] > '9') { ok = 0; break; }
                            if (cp > 0x10FFFF / 10) { ok = 0; break; }
                            cp = cp * 10 + (uint32_t)(in[k] - '0');
                        }
                    }
                    if (ok) {
                        if (cp < 0x80 && cp >= 0x20 && cp != '"' && cp != '&' && cp != '<' && cp != '>') {
                            dst[o++] = (char)cp;
                        } else if (cp >= 0x80 && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF)) {
                            if (append_utf8((unsigned char *)dst, dst_cap, &o, cp)) {
                                /* ok */
                            } else {
                                return o;
                            }
                        }
                        i = (size_t)(end - in) + 1;
                        continue;
                    }
                }
            }
        }
        dst[o++] = in[i];
        i++;
    }
    return o;
}

size_t i64_to_str(int64_t v, char *buf, size_t cap) {
    if (cap == 0) return 0;
    char tmp[24];
    size_t n = 0;
    uint64_t u;
    if (v < 0) { u = (uint64_t)(-(v + 1)) + 1; }
    else { u = (uint64_t)v; }
    do {
        tmp[n++] = (char)('0' + (u % 10));
        u /= 10;
    } while (u);
    size_t o = 0;
    if (v < 0) {
        if (o + 1 >= cap) return 0;
        buf[o++] = '-';
    }
    while (n > 0) {
        if (o + 1 >= cap) return o;
        buf[o++] = tmp[--n];
    }
    buf[o] = '\0';
    return o;
}

size_t i32_to_str(int32_t v, char *buf, size_t cap) {
    return i64_to_str((int64_t)v, buf, cap);
}

int str_is_printable_ascii(const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7E) return 0;
    }
    return 1;
}

/* ---- base64 ---- */

static const char B64_ENC[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

size_t base64_encode(const char *in, size_t in_len, char *out, size_t out_cap) {
    size_t o = 0;
    size_t i = 0;
    while (i < in_len) {
        unsigned char a = (unsigned char)in[i];
        unsigned char b = (i + 1 < in_len) ? (unsigned char)in[i + 1] : 0;
        unsigned char c = (i + 2 < in_len) ? (unsigned char)in[i + 2] : 0;
        if (o + 4 > out_cap) return 0;
        out[o++] = B64_ENC[a >> 2];
        out[o++] = B64_ENC[((a & 0x03) << 4) | (b >> 4)];
        if (i + 1 < in_len) {
            out[o++] = B64_ENC[((b & 0x0F) << 2) | (c >> 6)];
        } else {
            out[o++] = '=';
        }
        if (i + 2 < in_len) {
            out[o++] = B64_ENC[c & 0x3F];
        } else {
            out[o++] = '=';
        }
        i += 3;
    }
    if (o < out_cap) out[o] = '\0';
    return o;
}

int base64_decode(const char *in, size_t in_len, char *out, size_t out_cap, size_t *out_len) {
    size_t o = 0;
    size_t i = 0;
    /* 去掉尾部空白 */
    while (in_len > 0 && (in[in_len - 1] == '\n' || in[in_len - 1] == '\r' || in[in_len - 1] == ' ')) {
        in_len--;
    }
    while (i < in_len) {
        while (i < in_len && (in[i] == '\n' || in[i] == '\r')) i++;
        if (i >= in_len) break;
        int v0 = b64_val((unsigned char)in[i]);
        if (v0 < 0) return 0;
        int v1 = (i + 1 < in_len) ? b64_val((unsigned char)in[i + 1]) : -1;
        if (v1 < 0) return 0;
        if (o + 1 > out_cap) return 0;
        out[o++] = (char)((v0 << 2) | (v1 >> 4));
        if (i + 2 < in_len && in[i + 2] != '=') {
            int v2 = b64_val((unsigned char)in[i + 2]);
            if (v2 < 0) return 0;
            if (o + 1 > out_cap) return 0;
            out[o++] = (char)(((v1 & 0x0F) << 4) | (v2 >> 2));
            if (i + 3 < in_len && in[i + 3] != '=') {
                int v3 = b64_val((unsigned char)in[i + 3]);
                if (v3 < 0) return 0;
                if (o + 1 > out_cap) return 0;
                out[o++] = (char)(((v2 & 0x03) << 6) | v3);
                i += 4;
            } else {
                /* 3 字符组 + 1 个 '=' 填充: 已消费 4 字符 */
                i += 4;
            }
        } else {
            /* 2 字符组 + '==' 填充: 已消费 4 字符 */
            i += 4;
        }
    }
    *out_len = o;
    return 1;
}
