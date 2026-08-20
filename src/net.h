#ifndef DIAN115_NET_H
#define DIAN115_NET_H

#include "plugin.h"

/* 出站 HTTP GET 结果 */
typedef struct {
    int32_t status;        /* HTTP 状态码; <0 传输失败 */
    char *body;            /* 解码后的响应体 (bump 分配, 可能为 NULL) */
    size_t body_len;
    int truncated;         /* 响应被截断 */
    int proxy_used;
} NetResult;

/* 发起 GET 请求。
 *   url: 完整 https URL
 *   headers_json: 附加头 (可 NULL)
 *   timeout_ms / max_bytes
 * 返回 0 成功 (NetResult 有效), -1 失败。
 */
int net_get(const char *url, const char *headers_json, int32_t timeout_ms, int32_t max_bytes, NetResult *out);

/* 释放 NetResult (重置指针, 不真正 free) */
void net_result_free(NetResult *r);

#endif /* DIAN115_NET_H */
