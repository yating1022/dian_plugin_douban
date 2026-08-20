#ifndef DIAN115_JSON_H
#define DIAN115_JSON_H

#include "plugin.h"

/* 解析 (返回根节点 id, 失败 -1)。复用静态池, 下次解析前查询有效。 */
int json_parse(const char *text, size_t len);

/* 查询 */
int json_get_str(int node, const char **out, size_t *len);  /* 仅字符串节点 */
int json_get_int(int node, int32_t *out);                   /* 仅数字节点 */
int json_get_bool(int node, int *out);
int json_is_object(int node);
int json_is_array(int node);
int json_obj_get(int node, const char *key, size_t key_len); /* 返回成员值节点 */
int json_obj_gets(int node, const char *key);
int json_arr_get(int node, int index);
int json_arr_len(int node);
int json_path_get(int root, const char *path, size_t path_len);

/* 取节点在源文本中的原始 JSON span (含结构) */
int json_node_raw(int node, const char **text, size_t *len);

/* 将字符串节点的内容反转义 JSON 转义序列 (\" \\ \n \r \t \uXXXX) 写入 dst;
 * 返回写入长度。仅用于字符串节点。 */
size_t json_get_str_unescaped(int node, char *dst, size_t dst_cap);

#endif /* DIAN115_JSON_H */
