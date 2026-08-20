/*
 * net.c — 出站 HTTP (经 /network/requests)。
 *
 * 请求体 (host API):
 *   {
 *     "method":"GET","url":"https://...","headers":{...},
 *     "timeout_ms":15000,"max_response_bytes":2097152,
 *     "redirects":3,"proxy_mode":"direct"
 *   }
 * headers 可带 user-agent/referer 等; cookie 是 host 黑名单头, 不能发送。
 * 响应:
 *   {"data":{"status":200,"final_url":"...","headers":{...},
 *            "body":{"encoding":"base64","data":"..."},
 *            "truncated":false,"duration_ms":123,"proxy_used":false},
 *    "meta":{...}}
 *
 * 注意: 网络响应体最大 2MB, host 返回 base64。解码后放 bump 分配。
 * 2MB base64 ≈ 2.7MB 文本 — 响应缓冲用 PLUGIN_MAX_RESPONSE_BYTES 覆盖。
 */
#include "plugin.h"
#include "buf.h"
#include "net.h"
#include "json.h"

int host_request(const char *method, const char *path,
                 const char *headers_json, const char *body_json,
                 char *resp, size_t resp_cap, size_t *resp_len);

/* 网络请求用的大响应缓冲。
 * 真实链路双重 base64: host 返回 {body_base64: base64({data:{body:{data: base64(2MB)}}})}
 *   外层信封 ≈ (2.7MB 内层 JSON) × 4/3 ≈ 3.6MB, 故需要 4MB。
 * (max_response_bytes=2MB 由 host 截断, 实际 body 最大 2MB) */
#define NET_RESP_SIZE (4u * 1024u * 1024u)
static char net_resp[NET_RESP_SIZE];
/* body 解码目标 (静态复用; 2MB 网络 body base64 解码后略超 2MB, 多留 64KB) */
static char decoded_body[PLUGIN_MAX_RESPONSE_BYTES + 65536];
#define DECODED_CAP (sizeof(decoded_body))

void net_result_free(NetResult *r) {
    /* bump 不真正释放, 标记为无效即可 */
    r->body = NULL;
    r->body_len = 0;
    r->status = -1;
    r->truncated = 0;
    r->proxy_used = 0;
}

int net_get(const char *url, const char *headers_json, int32_t timeout_ms, int32_t max_bytes, NetResult *out) {
    static char body[4096];
    Buf b;
    buf_init(&b, body, sizeof(body));

    buf_puts(&b, "{\"method\":\"GET\",\"url\":");
    buf_put_json_str(&b, url);
    buf_puts(&b, ",\"headers\":");
    buf_puts(&b, headers_json ? headers_json : "{}");
    buf_puts(&b, ",\"timeout_ms\":");
    buf_put_i64(&b, timeout_ms);
    buf_puts(&b, ",\"max_response_bytes\":");
    buf_put_i64(&b, max_bytes);
    buf_puts(&b, ",\"redirects\":3,\"proxy_mode\":\"direct\"}");
    if (!buf_ok(&b)) {
        plog(LOG_ERROR, "net_get: body overflow");
        return -1;
    }

    size_t resp_len = 0;
    int rc = host_request("POST", "/plugin-api/v1/network/requests", NULL, body, net_resp, sizeof(net_resp), &resp_len);
    if (rc != 0) {
        out->status = -1;
        return -1;
    }

    int root = json_parse(net_resp, resp_len);
    if (root < 0) {
        plog(LOG_ERROR, "net_get: response unparsable");
        out->status = -1;
        return -1;
    }

    int data = json_obj_gets(root, "data");
    if (data < 0 || !json_is_object(data)) {
        /* problem 响应: 尝试读 code */
        const char *code; size_t cl;
        int cnode = json_obj_gets(root, "code");
        if (cnode >= 0 && json_get_str(cnode, &code, &cl)) {
            char tmp[64];
            size_t n = cl < sizeof(tmp) - 1 ? cl : sizeof(tmp) - 1;
            mem_cpy(tmp, code, n);
            tmp[n] = '\0';
            plog(LOG_ERROR, "net_get: problem code=%s", tmp);
        }
        out->status = -1;
        return -1;
    }

    int32_t st = 0;
    int snode = json_obj_gets(data, "status");
    if (snode >= 0) json_get_int(snode, &st);
    out->status = st;

    /* truncated */
    int tnode = json_obj_gets(data, "truncated");
    int tb = 0;
    if (tnode >= 0) json_get_bool(tnode, &tb);
    out->truncated = tb;

    /* proxy_used */
    int pnode = json_obj_gets(data, "proxy_used");
    int pb = 0;
    if (pnode >= 0) json_get_bool(pnode, &pb);
    out->proxy_used = pb;

    /* body */
    int bnode = json_obj_gets(data, "body");
    out->body = NULL;
    out->body_len = 0;
    if (bnode >= 0 && json_is_object(bnode)) {
        /* {"encoding":"base64","data":"..."} */
        int enc = json_obj_gets(bnode, "encoding");
        const char *e; size_t el;
        int is_base64 = 0;
        if (enc >= 0 && json_get_str(enc, &e, &el) && el == 6 && str_ncmp(e, "base64", 6) == 0) {
            is_base64 = 1;
        }
        int dnode = json_obj_gets(bnode, "data");
        if (dnode >= 0) {
            const char *ds; size_t dl;
            if (json_get_str(dnode, &ds, &dl)) {
                if (is_base64) {
                    /* base64 解码 */
                    if (dl > 0) {
                        size_t need = dl * 3 / 4 + 8;
                        if (need > DECODED_CAP) {
                            plog(LOG_ERROR, "net_get: body too large %u", (unsigned)need);
                            return -1;
                        }
                        size_t out_len = 0;
                        if (base64_decode(ds, dl, decoded_body, DECODED_CAP, &out_len)) {
                            if (out_len < DECODED_CAP) decoded_body[out_len] = '\0';
                            out->body = decoded_body;
                            out->body_len = out_len;
                        }
                    }
                } else {
                    /* utf8 或 json: 直接用原始 */
                    if (dl > 0) {
                        if (dl >= DECODED_CAP) {
                            plog(LOG_ERROR, "net_get: body too large %u", (unsigned)dl);
                            return -1;
                        }
                        mem_cpy(decoded_body, ds, dl);
                        decoded_body[dl] = '\0';
                        out->body = decoded_body;
                        out->body_len = dl;
                    }
                }
            }
        }
    }
    return 0;
}
