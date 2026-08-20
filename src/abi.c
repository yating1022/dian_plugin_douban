/*
 * abi.c — WASM ABI 导出/导入。
 *
 * 导出:
 *   memory                    线性内存 (max ≤ 16MB)
 *   dian115_alloc(len)->ptr   bump 分配器 (OOM 返回 0)
 *   dian115_invoke(ptr,len)   ABI 入口: 解析 envelope, 分发到 ops.c
 * 导入:
 *   dian115.host_call(req_ptr,req_len,resp_ptr,resp_cap)->i64
 *   dian115.log(ptr,len)
 */
#include "plugin.h"
#include "buf.h"
#include "json.h"

/* ---- 导入声明 (模块名 dian115) ---- */
__attribute__((import_module("dian115"), import_name("host_call")))
extern int64_t host_call(int32_t req_ptr, int32_t req_len, int32_t resp_ptr, int32_t resp_cap);

__attribute__((import_module("dian115"), import_name("log")))
extern void wasm_log(int32_t ptr, int32_t len);

/* ---- 内部函数声明 (ops.c) ---- */
void ops_dispatch(const char *envelope, size_t env_len, Buf *resp);

/* ---- 导出 memory ----
 * 真实 memory 由链接器 --export-memory 导出。 */

/* ---- bump 堆 ---- */
static unsigned char heap[PLUGIN_HEAP_SIZE];
static size_t heap_used = 0;

/* 响应存放: dian115_invoke 返回的响应 JSON */
static char invoke_response[PLUGIN_MAX_RESPONSE_BYTES];

__attribute__((export_name("dian115_alloc")))
int32_t dian115_alloc(int32_t len) {
    if (len < 0) return 0;
    size_t n = (size_t)len;
    if (n == 0) return 0;
    /* 4 字节对齐 */
    n = (n + 3u) & ~3u;
    if (heap_used + n > sizeof(heap)) {
        plog(LOG_ERROR, "alloc OOM: need=%u", (unsigned)n);
        return 0;
    }
    size_t off = heap_used;
    heap_used += n;
    /* 返回线性内存中的绝对地址: 调用方 (host) 直接写入该指针 */
    return (int32_t)(intptr_t)(heap + off);
}

/* 供内部使用的 alloc, 失败返回 NULL (dian115_alloc 返回绝对地址) */
void *heap_alloc(size_t n) {
    int32_t ptr = dian115_alloc((int32_t)n);
    if (ptr == 0) return NULL;
    return (void *)(intptr_t)ptr;
}

void heap_reset(void) {
    heap_used = 0;
}

void *heap_base(void) { return heap; }

/* ---- 日志 ---- */
#include <stdarg.h>
static void vlog(const char *level, const char *fmt, va_list ap) {
    static char line[1024];
    size_t o = 0;
    line[o++] = '[';
    for (const char *p = level; *p; p++) line[o++] = *p;
    line[o++] = ']';
    line[o++] = ' ';
    /* 简化 vsnprintf: 手写有限实现 */
    /* 支持 %s %d %u %ld %lu %x */
    for (const char *p = fmt; *p && o < sizeof(line) - 1; p++) {
        if (*p != '%') { line[o++] = *p; continue; }
        p++;
        if (!*p) break;
        if (*p == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s && o < sizeof(line) - 1) line[o++] = *s++;
        } else if (*p == 'd' || *p == 'i') {
            int v = va_arg(ap, int);
            char tmp[16]; size_t n = i32_to_str(v, tmp, sizeof(tmp));
            size_t k = 0; while (k < n && o < sizeof(line) - 1) line[o++] = tmp[k++];
        } else if (*p == 'u') {
            unsigned v = va_arg(ap, unsigned);
            char tmp[16]; size_t n = i64_to_str((int64_t)v, tmp, sizeof(tmp));
            size_t k = 0; while (k < n && o < sizeof(line) - 1) line[o++] = tmp[k++];
        } else if (*p == 'l') {
            p++;
            if (*p == 'd' || *p == 'u') {
                long v = va_arg(ap, long);
                char tmp[24]; size_t n = i64_to_str((int64_t)v, tmp, sizeof(tmp));
                size_t k = 0; while (k < n && o < sizeof(line) - 1) line[o++] = tmp[k++];
            }
        } else if (*p == 'x') {
            unsigned v = va_arg(ap, unsigned);
            char tmp[12]; size_t n = 0;
            static const char HEX[] = "0123456789abcdef";
            do { tmp[n++] = HEX[v & 0xF]; v >>= 4; } while (v);
            while (n > 0 && o < sizeof(line) - 1) line[o++] = tmp[--n];
        } else if (*p == '%') {
            line[o++] = '%';
        }
    }
    if (o < sizeof(line)) {
        line[o++] = '\n';
        wasm_log((int32_t)(intptr_t)line, (int32_t)o);
    }
}

void plog(const char *level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(level, fmt, ap);
    va_end(ap);
}

/* ---- host_call 包装 ---- */

/* 发起一次 host API 调用。
 *   method/path/headers_json/body_json(可为 NULL):
 *     需要时 body 会被 base64 编码后放入 body_base64 字段。
 *   resp: 输出缓冲区; resp_cap: 容量; resp_len: 实际长度。
 * 返回 0 成功, 非 0 失败 (传输层)。HTTP 状态在响应 JSON 内。
 */
int host_request(const char *method, const char *path,
                 const char *headers_json, const char *body_json,
                 char *resp, size_t resp_cap, size_t *resp_len) {
    /* 构造请求 JSON */
    static char req[PLUGIN_MAX_RESPONSE_BYTES];
    Buf b;
    buf_init(&b, req, sizeof(req));

    buf_puts(&b, "{\"method\":\"");
    buf_puts(&b, method);
    buf_puts(&b, "\",\"path\":\"");
    buf_puts(&b, path);
    buf_puts(&b, "\",\"headers\":");
    buf_puts(&b, headers_json ? headers_json : "{}");
    if (body_json) {
        buf_puts(&b, ",\"body_base64\":\"");
        static char b64[PLUGIN_MAX_RESPONSE_BYTES];
        size_t b64len = base64_encode(body_json, str_len(body_json), b64, sizeof(b64));
        buf_append(&b, b64, b64len);
        buf_puts(&b, "\"");
    }
    buf_puts(&b, "}");

    if (!buf_ok(&b)) {
        plog(LOG_ERROR, "host_request: request build overflow");
        return -1;
    }

    int32_t req_ptr = (int32_t)(intptr_t)req;
    int32_t req_len = (int32_t)b.len;
    int32_t resp_ptr = (int32_t)(intptr_t)resp;

    /* 首次尝试: 用最大容量 */
    int64_t result = host_call(req_ptr, req_len, resp_ptr, (int32_t)resp_cap);
    uint32_t status = (uint32_t)((uint64_t)result >> 32);
    uint32_t out_len = (uint32_t)((uint64_t)result & 0xFFFFFFFFu);

    if (status == HOST_CALL_STATUS_OK) {
        /* DIAN115 host 响应是信封: {"status":..., "headers":{...}, "body_base64":"..."}
         * 真正的 API 响应体 base64 编码在 body_base64 里, 需解包后返回给下游。
         * 若响应不是信封 (如 mock/旧 host 返回裸 body), 原样透传。 */
        int env_root = json_parse(resp, out_len);
        if (env_root >= 0) {
            int b64_node = json_obj_gets(env_root, "body_base64");
            if (b64_node >= 0) {
                const char *bs; size_t bl;
                if (json_get_str(b64_node, &bs, &bl)) {
                    /* 原地 base64 解码: 解码结果 ≤ 编码长度, 覆盖 resp 开头 */
                    size_t decoded = 0;
                    if (base64_decode(bs, bl, resp, resp_cap, &decoded)) {
                        *resp_len = decoded;
                        return 0;
                    }
                    plog(LOG_ERROR, "host_request: body_base64 decode failed");
                    return -4;
                }
            }
        }
        *resp_len = out_len;
        return 0;
    }
    if (status == HOST_CALL_STATUS_INSUFFICIENT) {
        /* resp_cap 即物理缓冲大小; 若不够, 重试只会越界写, 干净失败 */
        plog(LOG_ERROR, "host_request: buffer insufficient len=%u", out_len);
        return -2;
    }
    plog(LOG_ERROR, "host_request: host error status=%u", status);
    return -3;
}

/* ---- dian115_invoke ---- */
__attribute__((export_name("dian115_invoke")))
int64_t dian115_invoke(int32_t ptr, int32_t len) {
    if (ptr < 0 || len <= 0 || len > (int32_t)sizeof(heap)) {
        plog(LOG_ERROR, "invoke: bad args ptr=%d len=%d", ptr, len);
        return 0;
    }
    const char *envelope = (const char *)(intptr_t)ptr;

    /* 构造响应缓冲 */
    Buf resp;
    buf_init(&resp, invoke_response, sizeof(invoke_response));

    ops_dispatch(envelope, (size_t)len, &resp);

    /* 返回: 高32=响应指针, 低32=长度 */
    int64_t resp_ptr_i = (int64_t)(intptr_t)invoke_response;
    int64_t result = (resp_ptr_i << 32) | (int64_t)(resp.len & 0xFFFFFFFFu);
    return result;
}
