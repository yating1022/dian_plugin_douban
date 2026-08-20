/*
 * kv.c — KV 存储 CRUD 辅助。
 *
 * 经 host API:
 *   GET  /plugin-api/v1/kv/{key}
 *   PUT  /plugin-api/v1/kv/{key}   body: {"value": <json>}
 *
 * 响应形状:
 *   GET:  {"data":{"key":"...","value":<json>,"revision":"...","updated_at":"..."},"meta":{...}}
 *   PUT:  200 {"data":{"key":...,"value":...},"meta":{...}}
 */
#include "plugin.h"
#include "buf.h"
#include "kv.h"
#include "json.h"

int host_request(const char *method, const char *path,
                 const char *headers_json, const char *body_json,
                 char *resp, size_t resp_cap, size_t *resp_len);

static char kv_resp[PLUGIN_MAX_RESPONSE_BYTES];

static void build_kv_path(const char *key, char *path, size_t cap) {
    size_t o = 0;
    const char *base = "/plugin-api/v1/kv/";
    while (*base && o < cap - 1) path[o++] = *base++;
    const char *k = key;
    while (*k && o < cap - 1) path[o++] = *k++;
    path[o] = '\0';
}

int kv_get(const char *key, const char **value_out, size_t *value_len) {
    static char path[128];
    build_kv_path(key, path, sizeof(path));

    size_t resp_len = 0;
    int rc = host_request("GET", path, NULL, NULL, kv_resp, sizeof(kv_resp), &resp_len);
    if (rc != 0) return -1;

    int root = json_parse(kv_resp, resp_len);
    if (root < 0) return -1;

    int data = json_obj_gets(root, "data");
    if (data < 0 || !json_is_object(data)) return -1;
    int val = json_obj_gets(data, "value");
    if (val < 0) return -1;

    /* 取 value 原始 JSON (字符串节点去引号, 其他保留原样) */
    const char *vs;
    size_t vl;
    if (json_get_str(val, &vs, &vl)) {
        *value_out = vs;
        *value_len = vl;
        return 0;
    }
    if (json_node_raw(val, &vs, &vl)) {
        *value_out = vs;
        *value_len = vl;
        return 0;
    }
    return -1;
}

int kv_put(const char *key, const char *value_json) {
    static char path[128];
    build_kv_path(key, path, sizeof(path));

    /* body: {"value": <value_json>} */
    static char body[PLUGIN_MAX_RESPONSE_BYTES];
    Buf b;
    buf_init(&b, body, sizeof(body));
    buf_puts(&b, "{\"value\":");
    buf_puts(&b, value_json);
    buf_puts(&b, "}");
    if (!buf_ok(&b)) {
        plog(LOG_ERROR, "kv_put: body overflow");
        return -1;
    }

    /* PUT 需要稳定 Idempotency-Key (16-128 字符) */
    static char headers[256];
    buf_init(&b, headers, sizeof(headers));
    buf_puts(&b, "{\"Idempotency-Key\":\"kvput-doubanwish-");
    buf_puts(&b, key);
    buf_puts(&b, "-0001\"}");

    size_t resp_len = 0;
    int rc = host_request("PUT", path, headers, body, kv_resp, sizeof(kv_resp), &resp_len);
    if (rc != 0) return -1;

    int root = json_parse(kv_resp, resp_len);
    if (root < 0) return -1;
    int data = json_obj_gets(root, "data");
    if (data < 0) return -1;
    return 0;
}

int kv_get_history(const char **value_out, size_t *value_len) {
    return kv_get(KV_KEY_HISTORY, value_out, value_len);
}

int kv_put_history(const char *array_json) {
    return kv_put(KV_KEY_HISTORY, array_json);
}
