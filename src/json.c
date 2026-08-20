/*
 * json.c — 有界 JSON 解析器 + 查询辅助。
 *
 * 设计:
 *  - 解析整个输入到静态节点池 (JsonNode 数组), 节点引用源文本 span, 不复制字符串。
 *  - 受控递归: 深度上限 PLUGIN_MAX_JSON_DEPTH (64), 防止恶意深层 JSON 打爆栈。
 *  - 对象成员存为 [key_node, value_node, key_node, value_node, ...] 扁平列表。
 *  - 提供按路径查询: json_path_get(root, "data.items[0].profile_ref")。
 *
 * 注意: 节点池是进程级静态的; 每次 json_parse 复用同一池, 调用方在下次
 *       json_parse 之前使用查询结果。
 */
#include "plugin.h"
#include "json.h"

#define J_OBJECT 1
#define J_ARRAY  2
#define J_STRING 3
#define J_NUMBER 4
#define J_TRUE   5
#define J_FALSE  6
#define J_NULL   7

#define MAX_NODES 16384

typedef struct {
    int type;
    int32_t s, e;         /* 源文本 span */
    int32_t child_first;  /* 子节点在 child_list 的起始索引 */
    int32_t child_count;  /* object: 2*成员数; array: 元素数 */
} JsonNode;

static JsonNode nodes[MAX_NODES];
static int node_count = 0;

static int32_t child_list[MAX_NODES * 2];
static int child_list_count = 0;

/* 原始 (parent, child) 对, 解析后重排为每节点连续子区 (post-pass) */
static int32_t pair_parent[MAX_NODES];
static int32_t pair_child[MAX_NODES];
static int pair_count = 0;

static const char *src;
static size_t src_len;
static size_t pos;

static int root_id = -1;
static int parse_failed = 0;

static int new_node(int type, int32_t s, int32_t e) {
    if (node_count >= MAX_NODES) { parse_failed = 1; return -1; }
    JsonNode *n = &nodes[node_count];
    n->type = type;
    n->s = s;
    n->e = e;
    n->child_first = -1;
    n->child_count = 0;
    return node_count++;
}

static void add_child(int node, int child) {
    if (node < 0 || child < 0) return;
    JsonNode *n = &nodes[node];
    if (pair_count >= MAX_NODES) { parse_failed = 1; return; }
    pair_parent[pair_count] = node;
    pair_child[pair_count] = child;
    pair_count++;
    n->child_count++;
}

/* 重排: 使每个节点的子节点在 child_list 中连续 (DFS 追加会被深层后代打散) */
static void finalize_children(void) {
    /* 第一遍: 分配每个节点的 child_first (按节点 id 顺序) */
    int32_t pos = 0;
    for (int i = 0; i < node_count; i++) {
        nodes[i].child_first = pos;
        pos += nodes[i].child_count;
    }
    if (pos > MAX_NODES * 2) { parse_failed = 1; return; }
    /* 第二遍: 按 add 顺序填充到各自区域 */
    static int32_t cur[MAX_NODES];
    for (int i = 0; i < node_count; i++) cur[i] = nodes[i].child_first;
    for (int i = 0; i < pair_count; i++) {
        int p = pair_parent[i];
        int c = pair_child[i];
        if (p >= 0 && p < node_count && cur[p] < nodes[p].child_first + nodes[p].child_count) {
            child_list[cur[p]++] = c;
        }
    }
    child_list_count = pos;
}

static void skip_ws(void) {
    while (pos < src_len) {
        char c = src[pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') pos++;
        else break;
    }
}

static int peek(void) {
    if (pos >= src_len) return -1;
    return (unsigned char)src[pos];
}

static int parse_string_value(int depth) {
    int32_t s = (int32_t)pos;
    pos++; /* 跳过 " */
    while (pos < src_len) {
        char c = src[pos];
        if (c == '\\') {
            pos += 2;
            continue;
        }
        if (c == '"') {
            pos++;
            return new_node(J_STRING, s, (int32_t)pos);
        }
        pos++;
    }
    return -1;
}

static int parse_number_value(int depth) {
    int32_t s = (int32_t)pos;
    if (peek() == '-') pos++;
    while (pos < src_len) {
        char c = src[pos];
        if ((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') pos++;
        else break;
    }
    return new_node(J_NUMBER, s, (int32_t)pos);
}

static int parse_literal(const char *lit, int type) {
    size_t l = str_len(lit);
    if (pos + l <= src_len && str_ncmp(src + pos, lit, l) == 0) {
        pos += l;
        return new_node(type, (int32_t)(pos - l), (int32_t)pos);
    }
    return -1;
}

static int parse_value(int depth);

static int parse_object(int depth) {
    if (depth > PLUGIN_MAX_JSON_DEPTH) { parse_failed = 1; return -1; }
    int32_t s = (int32_t)pos;
    pos++; /* { */
    int node = new_node(J_OBJECT, s, -1);
    if (node < 0) return -1;
    skip_ws();
    if (peek() == '}') { pos++; nodes[node].e = (int32_t)pos; return node; }
    for (;;) {
        skip_ws();
        int key = parse_string_value(depth + 1);
        if (key < 0) return -1;
        skip_ws();
        if (peek() != ':') return -1;
        pos++;
        skip_ws();
        int val = parse_value(depth + 1);
        if (val < 0) return -1;
        add_child(node, key);
        add_child(node, val);
        skip_ws();
        if (peek() == ',') { pos++; continue; }
        if (peek() == '}') { pos++; nodes[node].e = (int32_t)pos; return node; }
        return -1;
    }
}

static int parse_array(int depth) {
    if (depth > PLUGIN_MAX_JSON_DEPTH) { parse_failed = 1; return -1; }
    int32_t s = (int32_t)pos;
    pos++; /* [ */
    int node = new_node(J_ARRAY, s, -1);
    if (node < 0) return -1;
    skip_ws();
    if (peek() == ']') { pos++; nodes[node].e = (int32_t)pos; return node; }
    for (;;) {
        skip_ws();
        int v = parse_value(depth + 1);
        if (v < 0) return -1;
        add_child(node, v);
        skip_ws();
        if (peek() == ',') { pos++; continue; }
        if (peek() == ']') { pos++; nodes[node].e = (int32_t)pos; return node; }
        return -1;
    }
}

static int parse_value(int depth) {
    skip_ws();
    int c = peek();
    if (c == '"') return parse_string_value(depth);
    if (c == '{') return parse_object(depth);
    if (c == '[') return parse_array(depth);
    if (c == '-' || (c >= '0' && c <= '9')) return parse_number_value(depth);
    if (c == 't') return parse_literal("true", J_TRUE);
    if (c == 'f') return parse_literal("false", J_FALSE);
    if (c == 'n') return parse_literal("null", J_NULL);
    return -1;
}

int json_parse(const char *text, size_t len) {
    src = text;
    src_len = len;
    pos = 0;
    node_count = 0;
    child_list_count = 0;
    pair_count = 0;
    root_id = -1;
    parse_failed = 0;

    skip_ws();
    int root = parse_value(0);
    if (root < 0 || parse_failed) return -1;
    skip_ws();
    if (pos != src_len) return -1;  /* 尾部有垃圾 */
    if (nodes[root].type != J_OBJECT && nodes[root].type != J_ARRAY) return -1;
    finalize_children();
    if (parse_failed) return -1;
    root_id = root;
    return root;
}

/* 提取字符串节点值 (未反转义, 原始 UTF-8 文本, 不含引号) */
int json_get_str(int node, const char **out, size_t *len) {
    if (node < 0 || node >= node_count) return 0;
    JsonNode *n = &nodes[node];
    if (n->type != J_STRING) return 0;
    *out = src + n->s + 1;
    *len = (size_t)(n->e - n->s - 2);
    return 1;
}

/* 字符串节点反转义: JSON 转义序列 → 实际字节 (UTF-8 透传 \uXXXX 为 UTF-8) */
size_t json_get_str_unescaped(int node, char *dst, size_t dst_cap) {
    if (node < 0 || node >= node_count || nodes[node].type != J_STRING) return 0;
    if (dst_cap == 0) return 0;
    JsonNode *n = &nodes[node];
    size_t o = 0;
    size_t i = n->s + 1;
    size_t end = (size_t)n->e - 1;
    while (i < end && o + 1 < dst_cap) {
        char c = src[i];
        if (c == '\\' && i + 1 < end) {
            char e = src[i + 1];
            switch (e) {
                case '"':  dst[o++] = '"';  i += 2; break;
                case '\\': dst[o++] = '\\'; i += 2; break;
                case '/':  dst[o++] = '/';  i += 2; break;
                case 'b':  dst[o++] = '\b'; i += 2; break;
                case 'f':  dst[o++] = '\f'; i += 2; break;
                case 'n':  dst[o++] = '\n'; i += 2; break;
                case 'r':  dst[o++] = '\r'; i += 2; break;
                case 't':  dst[o++] = '\t'; i += 2; break;
                case 'u': {
                    if (i + 6 <= end) {
                        uint32_t cp = 0;
                        int ok = 1;
                        for (int k = 0; k < 4; k++) {
                            unsigned char h = (unsigned char)src[i + 2 + k];
                            uint32_t hv;
                            if (h >= '0' && h <= '9') hv = h - '0';
                            else if (h >= 'a' && h <= 'f') hv = h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') hv = h - 'A' + 10;
                            else { ok = 0; break; }
                            cp = cp * 16 + hv;
                        }
                        if (ok) {
                            /* 编码为 UTF-8 */
                            size_t before = o;
                            if (cp < 0x80) {
                                dst[o++] = (char)cp;
                            } else if (cp < 0x800) {
                                if (o + 2 < dst_cap) {
                                    dst[o++] = (char)(0xC0 | (cp >> 6));
                                    dst[o++] = (char)(0x80 | (cp & 0x3F));
                                }
                            } else if (cp < 0x10000) {
                                if (o + 3 < dst_cap) {
                                    dst[o++] = (char)(0xE0 | (cp >> 12));
                                    dst[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                                    dst[o++] = (char)(0x80 | (cp & 0x3F));
                                }
                            } else if (cp <= 0x10FFFF) {
                                if (o + 4 < dst_cap) {
                                    dst[o++] = (char)(0xF0 | (cp >> 18));
                                    dst[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                                    dst[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                                    dst[o++] = (char)(0x80 | (cp & 0x3F));
                                }
                            }
                            if (o == before) return o;  /* 空间不足 */
                            i += 6;
                            break;
                        }
                    }
                    /* 无效 \u: 原样 */
                    dst[o++] = c;
                    i++;
                    break;
                }
                default:
                    dst[o++] = c;
                    i++;
                    break;
            }
        } else {
            dst[o++] = c;
            i++;
        }
    }
    dst[o] = '\0';
    return o;
}

int json_get_int(int node, int32_t *out) {
    if (node < 0 || node >= node_count) return 0;
    JsonNode *n = &nodes[node];
    if (n->type != J_NUMBER) return 0;
    char tmp[24];
    size_t span = (size_t)(n->e - n->s);
    if (span >= sizeof(tmp)) return 0;
    mem_cpy(tmp, src + n->s, span);
    tmp[span] = '\0';
    return str_to_i32(tmp, out);
}

int json_get_bool(int node, int *out) {
    if (node < 0 || node >= node_count) return 0;
    JsonNode *n = &nodes[node];
    if (n->type == J_TRUE) { *out = 1; return 1; }
    if (n->type == J_FALSE) { *out = 0; return 1; }
    return 0;
}

int json_is_object(int node) {
    return node >= 0 && node < node_count && nodes[node].type == J_OBJECT;
}
int json_is_array(int node) {
    return node >= 0 && node < node_count && nodes[node].type == J_ARRAY;
}

/* object 中按 key 查找成员值节点 */
int json_obj_get(int node, const char *key, size_t key_len) {
    if (!json_is_object(node)) return -1;
    JsonNode *n = &nodes[node];
    for (int32_t i = 0; i < n->child_count; i += 2) {
        int key_node = child_list[n->child_first + i];
        int val_node = child_list[n->child_first + i + 1];
        if (key_node < 0 || key_node >= node_count) return -1;
        JsonNode *k = &nodes[key_node];
        size_t kl = (size_t)(k->e - k->s - 2);
        if (kl == key_len && str_ncmp(src + k->s + 1, key, key_len) == 0) {
            return val_node;
        }
    }
    return -1;
}

/* 便捷: 传 C 字符串 key */
int json_obj_gets(int node, const char *key) {
    return json_obj_get(node, key, str_len(key));
}

/* 取节点在源文本中的原始 span (含结构, 未反转义) */
int json_node_raw(int node, const char **text, size_t *len) {
    if (node < 0 || node >= node_count) return 0;
    JsonNode *n = &nodes[node];
    if (n->s < 0 || n->e < 0 || n->s > n->e || (size_t)n->e > src_len) return 0;
    *text = src + n->s;
    *len = (size_t)(n->e - n->s);
    return 1;
}

/* 数组第 index 个元素 */
int json_arr_get(int node, int index) {
    if (!json_is_array(node)) return -1;
    JsonNode *n = &nodes[node];
    if (index < 0 || index >= n->child_count) return -1;
    return child_list[n->child_first + index];
}

int json_arr_len(int node) {
    if (!json_is_array(node)) return -1;
    return nodes[node].child_count;
}

/* 路径查询: "data.items[0].profile_ref" (纯 '点'+[idx] 语法) */
int json_path_get(int root, const char *path, size_t path_len) {
    int cur = root;
    size_t i = 0;
    char key[64];
    size_t key_len = 0;

    while (i <= path_len) {
        char c = (i < path_len) ? path[i] : '\0';
        if (c == '.' || c == '[' || c == '\0') {
            if (key_len > 0) {
                if (cur < 0) return -1;
                cur = json_obj_get(cur, key, key_len);
                if (cur < 0) return -1;
                key_len = 0;
            }
            if (c == '[') {
                i++;
                int idx = 0;
                int ok = 0;
                while (i < path_len && path[i] >= '0' && path[i] <= '9') {
                    idx = idx * 10 + (path[i] - '0');
                    ok = 1;
                    i++;
                }
                if (!ok || i >= path_len || path[i] != ']') return -1;
                i++;
                if (cur < 0) return -1;
                cur = json_arr_get(cur, idx);
                if (cur < 0) return -1;
                continue;
            }
            if (c == '\0') break;
            i++;
        } else {
            if (key_len < sizeof(key) - 1) key[key_len++] = c;
            i++;
        }
    }
    return cur;
}
