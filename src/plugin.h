/*
 * plugin.h — 豆瓣想看自动订阅 DIAN115 插件
 * 公共常量、类型与 ABI 契约。
 *
 * ABI 契约（dian115:plugin@1）:
 *   导出: memory, dian115_alloc(len:i32)->i32, dian115_invoke(ptr:i32,len:i32)->i64
 *   导入: dian115.host_call(req_ptr,req_len,resp_ptr,resp_cap)->i64 (仅此模块)
 *         dian115.log(ptr,len)
 *   禁止: WASI / env / 其他 host 导入 / libc
 */
#ifndef DIAN115_PLUGIN_H
#define DIAN115_PLUGIN_H

#include <stdint.h>
#include <stddef.h>

/* ---- ABI 常量 ---- */

/* host_call 返回值: 高 32 位为状态, 低 32 位为响应长度 */
#define HOST_CALL_STATUS_OK       0u
#define HOST_CALL_STATUS_INSUFFICIENT 1u
#define HOST_CALL_STATUS_ERROR    2u

/* 响应最大长度 (内存压力: 16MB 内装 2MB 网络响应, 见 PLUGIN_MAX_MEMORY) */
#define PLUGIN_MAX_RESPONSE_BYTES   (2u * 1024u * 1024u)   /* 2MB 上限 */
#define PLUGIN_STAGING_SIZE         (PLUGIN_MAX_RESPONSE_BYTES + 4096u) /* 网络响应暂存 */

/* 内存页 (64KB) */
#define PLUGIN_MEMORY_MB            32u
#define PLUGIN_MAX_PAGES            ((PLUGIN_MEMORY_MB * 1024u * 1024u) / 65536u)

/* bump 堆大小 (dian115_alloc 用; envelope/config/history 等小对象) */
#define PLUGIN_HEAP_SIZE            (1u * 1024u * 1024u)

/* 其他限制 */
#define PLUGIN_MAX_JSON_DEPTH       64u
#define PLUGIN_MAX_TITLE_LEN        256u
#define PLUGIN_MAX_LINK_LEN         512u
#define PLUGIN_MAX_URL_LEN          1024u
#define PLUGIN_MAX_IDKEY_LEN        160u
#define PLUGIN_MAX_USERS            32u
#define PLUGIN_MAX_HISTORY          2000u
#define PLUGIN_MAX_ITEMS_PER_USER   500u
#define PLUGIN_IDEMPOTENCY_PREFIX   "dwsub-douban-"

/* 状态码: 订阅创建响应 status 判断 */
#define HTTP_OK                     200
#define HTTP_CREATED                201
#define HTTP_ACCEPTED               202

/* ---- KV key ---- */
#define KV_KEY_CONFIG               "doubanwish_config"
#define KV_KEY_HISTORY              "doubanwish_history"

/* ---- 网络请求超时 ---- */
#define NET_TIMEOUT_MS              15000
#define NET_MAX_RESPONSE_BYTES      2097152

/* ---- 日志级别(简单前缀) ---- */
#define LOG_INFO   "I"
#define LOG_WARN   "W"
#define LOG_ERROR  "E"

/* ---- 工具函数 (str.c) ---- */

void *mem_cpy(void *dst, const void *src, size_t n);
void *mem_set(void *dst, int c, size_t n);
int mem_cmp(const void *a, const void *b, size_t n);
size_t str_len(const char *s);
int str_cmp(const char *a, const char *b);
int str_ncmp(const char *a, const char *b, size_t n);
int str_ncasecmp(const char *a, const char *b, size_t n);
char *str_find(const char *hay, const char *needle);
char *str_find_char(const char *s, char c);
/* 返回 c 在 s 中的偏移; 未找到返回 SIZE_MAX */
size_t str_find_char_off(const char *s, size_t len, char c);
int str_to_i64(const char *s, int64_t *out);     /* 十进制 */
int str_to_i32(const char *s, int32_t *out);
int str_starts_with(const char *s, const char *prefix);
void str_trim(char *s);                          /* 原地去首尾空白, 返回原地 */
int str_is_digits(const char *s);
/* URL 编码 (安全字符集: -_.~ 与字母数字), 写入 out (cap 为 out 容量) */
void url_encode(const char *in, char *out, size_t cap);
/* 反转义常用 XML 实体到 dst, 返回写入长度; 处理 &amp; &lt; &gt; &quot; &#39; &apos; */
size_t xml_entity_unescape(const char *in, size_t in_len, char *dst, size_t dst_cap);
/* 简单十进制整数格式化到 buf, 返回写入字符数 */
size_t i64_to_str(int64_t v, char *buf, size_t cap);
size_t i32_to_str(int32_t v, char *buf, size_t cap);
/* 检查字符串是否只含可打印 ASCII (用于 JSON 校验) */
int str_is_printable_ascii(const char *s, size_t len);
/* base64 */
size_t base64_encode(const char *in, size_t in_len, char *out, size_t out_cap);
int base64_decode(const char *in, size_t in_len, char *out, size_t out_cap, size_t *out_len);

/* ---- 日志 (abi.c) ---- */
void plog(const char *level, const char *fmt, ...);  /* 通过 dian115.log */

/* ---- ABI 内部 (abi.c, 跨模块使用) ---- */
void *heap_alloc(size_t n);      /* bump 分配, 失败返回 NULL */
void heap_reset(void);
void *heap_base(void);
int host_request(const char *method, const char *path,
                 const char *headers_json, const char *body_json,
                 char *resp, size_t resp_cap, size_t *resp_len);

#endif /* DIAN115_PLUGIN_H */
