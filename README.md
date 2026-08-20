# 豆瓣想看自动订阅 (dian_plugin_douban)

DIAN115 平台插件：直连豆瓣网页，监控一个或多个豆瓣用户的「想看」列表，自动为其中的影视条目在 DIAN115 中创建订阅。

- 语言：C → WebAssembly（无 libc，纯 hand-written）
- ABI：`dian115:plugin@1`
- 数据源：豆瓣公开页 `https://movie.douban.com/people/{userid}/wish`（无需 RSSHub、无需 Cookie）
- 依赖：TMDB API（把豆瓣标题解析为 `tmdb_id`）

## 功能

- **多用户**：配置 `userids`（每行一个豆瓣用户 ID），每个用户独立抓取。
- **自动订阅**：对每条想看条目，先查 TMDB 拿到 `tmdb_id`，再调用 DIAN115 订阅 API 创建订阅。
- **类型过滤**：可选只订阅电影 / 只订阅电视剧（豆瓣页面不编码类型，实际按 TMDB 解析结果过滤）。
- **去重**：已处理的条目（按豆瓣 ID）记录在 KV，定时任务不会重复创建订阅。
- **定时同步**：注册 job `sync_wishlist`（默认每天 08:17），也可在 UI 手动「立即同步」。

> 本插件**不做评分过滤**——所有命中类型过滤的条目都直接订阅。

## 安装

1. 构建插件包（见下），得到 `dist/dian_plugin_douban.d115p`。
2. 在 DIAN115 的插件管理页上传 `.d115p` 安装。
3. 打开插件设置：
   - **豆瓣用户 ID**：每行一个。在豆瓣任意页面 URL 中 `people/` 后面的数字串，例如 `https://www.douban.com/people/162416517/` → `162416517`。
   - **TMDB API Key**：到 <https://www.themoviedb.org/settings/api> 申请（需要 TMDB 账号）。插件用它把豆瓣标题解析成 TMDB ID。
   - **媒体类型过滤**：勾选要订阅的类型。
   - **启用自动订阅**：总开关。
4. 保存后点「立即同步」验证，或等定时任务运行。插件直连豆瓣公开页，无需任何额外服务。

## 构建

### 依赖

- C 编译器：`clang-20` / `lld-20`（目标 `wasm32-unknown-unknown`）
- Node.js ≥ 20（内置 WebAssembly，用于静态检查与功能测试）
- Python 3（打包脚本；`--key` 签名需要 `cryptography`）

### 编译与测试

```bash
# 编译 WASM → dist/plugin.wasm
make build          # 需要 GNU make; 无 make 时可直接调用 .toolchain/bin/clang (见 Makefile)

# 静态检查: imports/exports/memory 上限/无 WASI
node test/verify.mjs

# 功能 harness: mock dian115 host 跑 health/state/save_config/sync/中文往返/截断
node test/harness.mjs
```

### 打包

```bash
# 生成 integrity.json + 占位 signature.json + .d115p (未签名, 安装器会拒绝)
python3 packaging/build_integrity.py

# 用真实 Ed25519 私钥签名 (key_id 会校验 == manifest.publisher.key_id)
python3 packaging/build_integrity.py --key mykey.pem
```

签名输入（RFC 8785 JCS）：

```
DIAN115-PLUGIN-PACKAGE-V1\0 JCS(manifest.json)\0 JCS(integrity.json)
```

`manifest.publisher.key_id` 需等于 `ed25519:` + `base64url(SHA-256(raw_public_key))`。
签名工具链完备前，先用占位 `PLACEHOLDER_KEY_ID` 分发测试包。

## 工作原理

```
配置 (userids / tmdb_api_key / media_types / enabled)
   │
   ▼ 每 userid, 分页 (每页 15 条, ?start={off}&sort=time, 页数取 data-total-page)
GET https://movie.douban.com/people/{userid}/wish?start=N&sort=time
   │  (公开 HTML)
   ▼ 解析 <div class="item comment-item">: 主标题(<em>第一段) / link / 日期
提取 doubanid (link 中 subject/<id>)
   │  已在历史 → skip (去重)
   ▼ 查 TMDB: 先 movie 后 tv (带年份)
   │  解析失败 → fail
   ▼ 类型过滤 + 取 profile (aggregate/pt)
POST /plugin-api/v1/subscriptions   (幂等键 dwsub-<doubanid>)
   ▼
写 KV 历史 doubanwish_history
```

### 已知限制

- 豆瓣页面不编码媒体类型，movie/tv 以 TMDB 解析结果为准（先 movie 后 tv，同时存在按 movie 订阅）。
- 标题以 `<em>` 内第一个 `/` 分隔段为主标题（如「星际特工：千星之城 / Valérian…」→「星际特工：千星之城」）。
- 每次同步分页抓取全部 userids 的完整列表，条目量大时较慢（单请求超时 15s，单用户最多 20 页/300 条）。
- 豆瓣想看页是公开页面（无需 Cookie）；若豆瓣后续对该页加反爬，可能需要调整请求头。
- `publisher.key_id` 当前为占位值，正式发布前需补签名。

## 目录结构

```
manifest.json            # 插件元数据 / 能力 / jobs
ui.schema.json           # 声明式 UI (设置表单 + 历史表格)
Makefile                 # build / verify / test / pack
src/                     # C 源码 (零 libc)
test/                    # verify.mjs (静态检查) + harness.mjs (功能测试)
packaging/build_integrity.py  # integrity + 签名 + 打包
dist/                    # plugin.wasm + integrity.json + signature.json + .d115p
```

## License

MIT
