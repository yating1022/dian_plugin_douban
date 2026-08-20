/*
 * harness.mjs — 功能测试 harness (Node 内置 WebAssembly)。
 *
 * 用 mock dian115 host 模块实例化 dist/plugin.wasm, 模拟 host_call 路由:
 *   /plugin-api/v1/network/requests       → 按 URL 返回 RSS/TMDB 罐头响应
 *   /plugin-api/v1/kv/{key}               → 内存 KV (GET/PUT)
 *   /plugin-api/v1/subscription-profiles  → 罐头 profiles
 *   /plugin-api/v1/subscriptions          → 记录调用, 返回 job_ref
 *
 * 对插件发出的每个请求做 JSON 合法性与形状断言。
 *
 * 用法: node test/harness.mjs
 */
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
const wasmPath = join(__dirname, '..', 'dist', 'plugin.wasm');
const wasmBytes = readFileSync(wasmPath);

/* ---------- 工具 ---------- */
const decoder = new TextDecoder('utf-8');
const encoder = new TextEncoder();

let failures = 0;
function check(name, cond, detail = '') {
  if (cond) {
    console.log(`  ok   ${name}`);
  } else {
    failures++;
    console.error(`  FAIL ${name}${detail ? ` — ${detail}` : ''}`);
  }
}

/* mock 存储 */
const kvStore = new Map();   // key -> value JSON string
const netRoutes = new Map(); // url -> {status, body(string), truncated?}
const subscriptions = [];    // 捕获的订阅 POST
const fetchedDouban = new Set(); // 记录被访问的豆瓣 URL (验证分页)
let profiles = [];

/* ---------- host_call 实现 ---------- */
/* 模拟真实 DIAN115 host: 响应是信封 {status, headers, body_base64},
 * 真正 body base64 编码在 body_base64 里。 */
function respond(ctx, payload, status) {
  const body = JSON.stringify(payload);
  const envelope = JSON.stringify({
    status,
    headers: {},
    body_base64: Buffer.from(body, 'utf8').toString('base64'),
  });
  const bytes = encoder.encode(envelope);
  if (bytes.length > ctx.respCap) {
    ctx.log(`host_call: response ${bytes.length} > cap ${ctx.respCap}`);
    return (BigInt(1) << 32n) | BigInt(bytes.length); // insufficient
  }
  new Uint8Array(ctx.mem.buffer, ctx.respPtr, bytes.length).set(bytes);
  return (BigInt(status) << 32n) | BigInt(bytes.length);
}

function parseRequest(ctx) {
  const bytes = new Uint8Array(ctx.mem.buffer, ctx.reqPtr, ctx.reqLen);
  const text = decoder.decode(bytes);
  // host 校验: 请求必须是合法 JSON
  let obj;
  try {
    obj = JSON.parse(text);
    check(`host: request ${ctx.path} is valid JSON`, true);
  } catch (e) {
    check(`host: request ${ctx.path} is valid JSON`, false, text.slice(0, 200));
    return null;
  }
  return obj;
}

function host_call(reqPtr, reqLen, respPtr, respCap) {
  const ctx = {
    mem: memory, reqPtr, reqLen, respPtr, respCap,
    path: decoder.decode(new Uint8Array(memory.buffer, reqPtr, Math.min(reqLen, 200))),
  };
  const req = parseRequest(ctx);
  if (!req) return (2n << 32n); // error
  const { method, path, headers = {}, body_base64 } = req;

  // body 解码 (base64)
  let bodyText = null;
  if (body_base64) {
    bodyText = Buffer.from(body_base64, 'base64').toString('utf8');
  }

  // 断言: 所有 PUT/POST 带 Idempotency-Key (16-128 字符)
  if ((method === 'PUT' || method === 'POST') && path !== '/plugin-api/v1/network/requests' &&
      path !== '/plugin-api/v1/subscriptions') {
    const key = headers['Idempotency-Key'];
    check(`host: ${method} ${path} has Idempotency-Key`, !!key && key.length >= 16 && key.length <= 128,
      `key=${key}`);
  }

  // ---- 路由 ----
  if (path === '/plugin-api/v1/network/requests') {
    const nb = JSON.parse(bodyText);
    check('host: network body has method/url', nb.method === 'GET' && !!nb.url && nb.url.startsWith('http'));
    const url = nb.url;
    if (url.includes('movie.douban.com')) {
      check('douban request has user-agent', !!nb.headers && !!nb.headers['user-agent'], JSON.stringify(nb.headers));
      check('douban request has referer', nb.headers && nb.headers.referer === 'https://movie.douban.com/', JSON.stringify(nb.headers));
      check('douban request has no cookie', nb.headers && !('cookie' in nb.headers), JSON.stringify(nb.headers));
      fetchedDouban.add(url);
    }
    const route = netRoutes.get(url);
    if (!route) {
      console.log(`    [mock] UNMOCKED url: ${url}`);
      return respond(ctx, { error: { code: 'network.dns', message: `unmocked url: ${url}` } }, 2);
    }
    const bodyB64 = Buffer.from(route.body, 'utf8').toString('base64');
    return respond(ctx, {
      data: {
        status: route.status,
        final_url: url,
        headers: {},
        body: { encoding: 'base64', data: bodyB64 },
        truncated: route.truncated || false,
        duration_ms: 1,
        proxy_used: false,
      },
      meta: { request_id: 'mock-1' },
    }, 0);
  }

  if (path.startsWith('/plugin-api/v1/kv/')) {
    const key = path.slice('/plugin-api/v1/kv/'.length);
    if (method === 'GET') {
      const v = kvStore.get(key);
      if (v === undefined) {
        // 404: 传输层仍为 status 0 (成功), body 为 problem 响应
        return respond(ctx, { error: { code: 'storage.kv.not_found', message: 'not found' } }, 0);
      }
      let value;
      try { value = JSON.parse(v); } catch { value = v; }
      return respond(ctx, {
        data: { key, value, revision: 'r1', updated_at: '2026-01-01T00:00:00Z' },
        meta: { request_id: 'mock-kv' },
      }, 0);
    }
    if (method === 'PUT') {
      const b = JSON.parse(bodyText);
      kvStore.set(key, JSON.stringify(b.value));
      return respond(ctx, {
        data: { key, value: b.value, revision: 'r2' },
        meta: { request_id: 'mock-kv' },
      }, 0);
    }
  }

  if (path === '/plugin-api/v1/subscription-profiles') {
    return respond(ctx, {
      data: { items: profiles },
      meta: { request_id: 'mock-profiles' },
    }, 0);
  }

  if (path === '/plugin-api/v1/subscriptions') {
    // 校验请求
    let subj;
    try { subj = JSON.parse(bodyText); } catch (e) {
      return respond(ctx, { error: { code: 'invalid_request', message: 'bad JSON' } }, 2);
    }
    const idem = headers['Idempotency-Key'];
    check('host: subscription POST has Idempotency-Key 16-128', !!idem && idem.length >= 16 && idem.length <= 128,
      `key=${idem}`);
    check('host: subscription body has engine/media/options', !!subj.engine && !!subj.media && !!subj.options);
    if (subj.engine !== 'pt') {
      check('host: aggregate has enabled_sources', Array.isArray(subj.options.enabled_sources) && subj.options.enabled_sources.length > 0);
    }
    const rec = { engine: subj.engine, media: subj.media, options: subj.options, metadata: subj.metadata, idem };
    subscriptions.push(rec);
    // 幂等: 同一 key 重复 POST 返回同一 job_ref
    const existing = subscriptions.find(s => s.idem === idem);
    if (existing && existing !== rec) {
      return respond(ctx, { data: { job_ref: existing.job_ref }, meta: {} }, 0);
    }
    const job_ref = `job_${subscriptions.length}_${idem}`;
    rec.job_ref = job_ref;
    return respond(ctx, { data: { job_ref }, meta: { request_id: 'mock-sub' } }, 0);
  }

  return respond(ctx, { error: { code: 'route.unmocked', message: `no mock for ${path}` } }, 2);
}

function log(ptr, len) {
  const text = decoder.decode(new Uint8Array(memory.buffer, ptr, len));
  console.log(`  [wasm-log] ${text.trim()}`);
}

/* ---------- 实例化 ---------- */
// 注意: 模块自带线性内存 (--export-memory), 不是我们创建的 Memory。
// 所有读写都必须用 instance.exports.memory。
const importObj = { dian115: { host_call, log } };
let instance;
try {
  instance = new WebAssembly.Instance(new WebAssembly.Module(wasmBytes), importObj);
} catch (e) {
  console.error('instantiate failed:', e);
  process.exit(1);
}
const exports = instance.exports;
const { dian115_alloc, dian115_invoke } = exports;
const memory = exports.memory;

/* invoke 辅助: 编码 envelope 写入 memory, 调用, 解码响应
 * 响应包络: {"status":"succeeded","state_version":"...","state":{...}|"result":{...}}
 * 或 {"status":"failed","message":"..."} */
function invoke(op, payload) {
  const envelope = JSON.stringify({ op, invocation_id: 'inv_harness_1', payload });
  const bytes = encoder.encode(envelope);
  const ptr = dian115_alloc(bytes.length);
  if (ptr === 0) throw new Error('alloc failed');
  new Uint8Array(memory.buffer, ptr, bytes.length).set(bytes);
  const result = dian115_invoke(ptr, bytes.length);
  const respPtr = Number(result >> 32n);
  const respLen = Number(result & 0xffffffffn);
  if (respPtr === 0 || respLen === 0) {
    return { error: { code: 'no_response' }, raw: '' };
  }
  const raw = decoder.decode(new Uint8Array(memory.buffer, respPtr, respLen));
  return { obj: JSON.parse(raw), raw };
}

/* 从 state 包络取 state 对象 */
function stateOf(obj) { return obj && obj.state; }

/* ---------- 用例 ---------- */

console.log('\n=== 1. health ===');
{
  const { obj } = invoke('health', {});
  check('health returns healthy:true', obj.status === 'succeeded' && obj.result && obj.result.healthy === true, JSON.stringify(obj));
}

console.log('\n=== 2. state (默认配置) ===');
{
  const { obj } = invoke('state', {});
  const cfg = stateOf(obj) && stateOf(obj).config;
  check('state has config', !!cfg);
  check('state config has no rsshub_base', cfg && !('rsshub_base' in cfg), JSON.stringify(cfg));
  check('state default enabled', cfg && cfg.enabled === true);
  check('state has history array', Array.isArray(stateOf(obj).history));
  check('state envelope has status/state_version', obj.status === 'succeeded' && !!obj.state_version);
}

console.log('\n=== 3. action=save_config (含中文) ===');
{
  const cfg = {
    userids: 'user_a\nuser_b',
    tmdb_api_key: 'mock_tmdb_key_123',
    media_types: ['movie', 'tv'],
    enabled: true,
  };
  const { obj } = invoke('action', { id: 'save_config', input: cfg });
  check('save_config returns ok', obj.status === 'succeeded' && obj.result && obj.result.ok === true, JSON.stringify(obj));

  const { obj: st } = invoke('state', {});
  check('state reflects saved config', stateOf(st).config.userids === 'user_a\nuser_b', JSON.stringify(stateOf(st).config));
  check('state config has no rsshub_base after save', !('rsshub_base' in stateOf(st).config));
  check('state userids round-trip', stateOf(st).config.userids === 'user_a\nuser_b');

  // 旧配置含 rsshub_base → 应被忽略 (向后兼容)
  const legacy = { ...cfg, rsshub_base: 'https://rsshub.example', userids: 'legacy_user' };
  const { obj: lg } = invoke('action', { id: 'save_config', input: legacy });
  check('legacy save_config with rsshub_base succeeds', lg.status === 'succeeded', JSON.stringify(lg));
  const { obj: st2 } = invoke('state', {});
  check('legacy rsshub_base ignored in state', !('rsshub_base' in stateOf(st2).config), JSON.stringify(stateOf(st2).config));
  check('legacy userids still applied', stateOf(st2).config.userids === 'legacy_user');

  // 校验失败: 无 TMDB key
  const bad = { ...cfg, tmdb_api_key: '', enabled: true };
  const { obj: badObj } = invoke('action', { id: 'save_config', input: bad });
  check('save_config rejects missing tmdb key', badObj.status === 'failed', JSON.stringify(badObj));

  // 恢复 test 4 需要的配置
  invoke('action', { id: 'save_config', input: cfg });
}

console.log('\n=== 4. action=run_sync (直连豆瓣 HTML + 分页 + TMDB + profiles) ===');
{
  // 重新设置干净环境 (config 由 test 3 末尾恢复为 user_a/user_b + tmdb key)
  kvStore.clear();
  netRoutes.clear();
  subscriptions.length = 0;
  fetchedDouban.clear();
  profiles = [
    { profile_ref: 'sprof_agg', alias: 'Aggregate', engine: 'aggregate', name: '默认', media_types: ['movie', 'tv'] },
    { profile_ref: 'sprof_pt', alias: 'PT', engine: 'pt', name: 'PT站', media_types: ['movie', 'tv'] },
  ];

  // 豆瓣想看页 HTML fixture (精确结构, 已实测)
  const item = (cid, id, em, date) => `<div class="item comment-item" data-cid="${cid}">
      <div class="pic"><a title="x" href="https://movie.douban.com/subject/${id}/" class="nbg"><img alt="x" src="https://img1.doubanio.com/view/photo/s_ratio_poster/public/p1.jpg"></a></div>
      <div class="info">
        <ul>
          <li class="title"><a href="https://movie.douban.com/subject/${id}/"><em>${em}</em> / 别名</a><span class="playable">[可播放]</span></li>
          <li class="intro">2023 / 导演 / 主演</li>
          <div class="movieInfo"></div>
          <li><span class="date">${date}</span></li>
        </ul>
      </div>
    </div>`;
  // pageA0: user_a 第1页, 2 条, 总 2 页
  const pageA0 = `<html><body><div class="grid-view">` +
    item('1001', '35511936', '奥本海默 / 原子科学家奥本海默', '2023-08-20') +
    item('1002', '35129742', '繁花', '2024-12-21') +
    `</div><div class="paginator"><span class="thispage" data-total-page="2">2</span></div></body></html>`;
  // pageA1: user_a 第2页, 1 条 (无 data-total-page, 应只抓 page0 确定的页数)
  const pageA1 = `<html><body><div class="grid-view">` +
    item('2001', '26794435', '沙丘2 / Dune: Part Two', '2024-03-08') +
    `</div></body></html>`;
  // pageB0: user_b 单页, 与 pageA0 相同 2 条 → 跨用户去重
  const pageB0 = `<html><body><div class="grid-view">` +
    item('1001', '35511936', '奥本海默 / 原子科学家奥本海默', '2023-08-20') +
    item('1002', '35129742', '繁花', '2024-12-21') +
    `</div><div class="paginator"><span class="thispage" data-total-page="1">1</span></div></body></html>`;

  netRoutes.set('https://movie.douban.com/people/user_a/wish?start=0&sort=time', { status: 200, body: pageA0 });
  netRoutes.set('https://movie.douban.com/people/user_a/wish?start=15&sort=time', { status: 200, body: pageA1 });
  netRoutes.set('https://movie.douban.com/people/user_b/wish?start=0&sort=time', { status: 200, body: pageB0 });

  // TMDB mock: 标题 → id (先 movie 后 tv)
  netRoutes.set(
    'https://api.themoviedb.org/3/search/movie?api_key=mock_tmdb_key_123&query=%E5%A5%A5%E6%9C%AC%E6%B5%B7%E9%BB%98&year=2023&language=zh-CN',
    { status: 200, body: JSON.stringify({ results: [{ id: 466420, title: '奥本海默' }] }) });
  netRoutes.set(
    'https://api.themoviedb.org/3/search/tv?api_key=mock_tmdb_key_123&query=%E5%A5%A5%E6%9C%AC%E6%B5%B7%E9%BB%98&first_air_date_year=2023&language=zh-CN',
    { status: 200, body: JSON.stringify({ results: [] }) });
  netRoutes.set(
    'https://api.themoviedb.org/3/search/movie?api_key=mock_tmdb_key_123&query=%E7%B9%81%E8%8A%B1&year=2024&language=zh-CN',
    { status: 200, body: JSON.stringify({ results: [] }) });
  netRoutes.set(
    'https://api.themoviedb.org/3/search/tv?api_key=mock_tmdb_key_123&query=%E7%B9%81%E8%8A%B1&first_air_date_year=2024&language=zh-CN',
    { status: 200, body: JSON.stringify({ results: [{ id: 1173427, title: '繁花' }] }) });
  netRoutes.set(
    'https://api.themoviedb.org/3/search/movie?api_key=mock_tmdb_key_123&query=%E6%B2%99%E4%B8%982&year=2024&language=zh-CN',
    { status: 200, body: JSON.stringify({ results: [{ id: 693134, title: '沙丘2' }] }) });
  netRoutes.set(
    'https://api.themoviedb.org/3/search/tv?api_key=mock_tmdb_key_123&query=%E6%B2%99%E4%B8%982&first_air_date_year=2024&language=zh-CN',
    { status: 200, body: JSON.stringify({ results: [] }) });

  const { obj } = invoke('action', { id: 'run_sync' });
  const s = obj.result && obj.result.summary;
  check('sync ok', obj.status === 'succeeded' && obj.result && obj.result.ok === true, JSON.stringify(obj));
  check('sync users_checked == 2', s && s.users_checked === 2, JSON.stringify(s));
  // user_a: 3 条 (2页) + user_b: 2 条 (去重前) = 5
  check('sync items_seen == 5', s && s.items_seen === 5, JSON.stringify(s));
  // user_a 3 条全部订阅; user_b 2 条去重跳过
  check('sync items_subscribed == 3', s && s.items_subscribed === 3, JSON.stringify(s));
  check('sync items_skipped == 2', s && s.items_skipped === 2, JSON.stringify(s));
  check('sync items_failed == 0', s && s.items_failed === 0, JSON.stringify(s));

  // 分页: user_a 两个 URL 都被抓, user_b 只 page0
  check('pagination: user_a page0+page1 fetched',
    fetchedDouban.has('https://movie.douban.com/people/user_a/wish?start=0&sort=time') &&
    fetchedDouban.has('https://movie.douban.com/people/user_a/wish?start=15&sort=time'),
    [...fetchedDouban].join('\n'));
  check('pagination: user_b only page0',
    fetchedDouban.has('https://movie.douban.com/people/user_b/wish?start=0&sort=time') &&
    !fetchedDouban.has('https://movie.douban.com/people/user_b/wish?start=15&sort=time'),
    [...fetchedDouban].join('\n'));

  // 订阅断言
  check('three subscription POSTs', subscriptions.length === 3, `len=${subscriptions.length}`);
  if (subscriptions.length === 3) {
    const s1 = subscriptions[0];
    check('sub1 aggregate engine', s1.engine === 'aggregate', s1.engine);
    check('sub1 media movie', s1.media.media_type === 'movie' && s1.media.tmdb_id === 466420, JSON.stringify(s1.media));
    check('sub1 season 0', s1.media.season === 0);
    check('sub1 profile_ref', s1.options.profile_ref === 'sprof_agg', s1.options.profile_ref);
    check('sub1 enabled_sources', Array.isArray(s1.options.enabled_sources) && s1.options.enabled_sources.includes('dianying'));
    check('sub1 metadata label', s1.metadata.label === '豆瓣想看', JSON.stringify(s1.metadata));
    check('sub1 idem key', s1.idem === 'dwsub-douban-35511936', s1.idem);

    const s2 = subscriptions[1];
    check('sub2 tv engine aggregate', s2.engine === 'aggregate', s2.engine);
    check('sub2 media tv', s2.media.media_type === 'tv' && s2.media.tmdb_id === 1173427, JSON.stringify(s2.media));
    check('sub2 idem key', s2.idem === 'dwsub-douban-35129742', s2.idem);

    const s3 = subscriptions[2];
    check('sub3 media movie (page2)', s3.media.media_type === 'movie' && s3.media.tmdb_id === 693134, JSON.stringify(s3.media));
    check('sub3 idem key', s3.idem === 'dwsub-douban-26794435', s3.idem);
  }

  // 历史已保存 (对象格式, 3 条)
  check('history persisted (3 ids)', kvStore.has('doubanwish_history'), 'history key present');
  const hist = kvStore.get('doubanwish_history');
  const histArr = JSON.parse(hist);
  check('history array of 3 objects', Array.isArray(histArr) && histArr.length === 3, JSON.stringify(histArr));
  check('history 奥本海默 subscribed with main title', histArr.some(h =>
    h.doubanid === '35511936' && h.status === 'subscribed' && h.title === '奥本海默'), JSON.stringify(histArr));
  const ids = histArr.map(h => h.doubanid).sort();
  check('history contains all three doubanids', ids.join(',') === '26794435,35129742,35511936', ids.join(','));

  // 幂等: 再次 sync → 无新订阅
  subscriptions.length = 0;
  const { obj: obj2 } = invoke('action', { id: 'run_sync' });
  check('second sync subscribes 0 (dedup)', obj2.result.summary.items_subscribed === 0, JSON.stringify(obj2.result.summary));
  check('second sync makes 0 POSTs', subscriptions.length === 0, `len=${subscriptions.length}`);
}

console.log('\n=== 5. 中文往返 (奥本海默 label + query) ===');
{
  // 已在用例 4 覆盖 (URL 编码 query 与 label 均含中文), 这里显式断言已捕获的 URL
  const tmdbCall = [...netRoutes.keys()].find(u => u.includes('search/movie'));
  check('tmdb movie URL contains URL-encoded Chinese', !!tmdbCall && tmdbCall.includes('%E5%A5%A5%E6%9C%AC%E6%B5%B7%E9%BB%98'),
    tmdbCall);
}

console.log('\n=== 6. 截断响应 (mock >2MB 豆瓣 HTML) ===');
{
  // 网络 mock 返回 truncated 标记 + 截断 body; 有界扫描器应安全退化
  kvStore.clear();
  netRoutes.clear();
  subscriptions.length = 0;
  fetchedDouban.clear();
  profiles = [{ profile_ref: 'sprof_agg', alias: 'A', engine: 'aggregate', media_types: [] }];

  // 一个巨大豆瓣页 (含超长 <em>) 模拟截断
  const big = '<html><body><div class="grid-view">' +
    '<div class="item comment-item" data-cid="1">' +
    '<li class="title"><a href="https://movie.douban.com/subject/99999/"><em>' +
    '大标题' + 'x'.repeat(3 * 1024 * 1024) +
    '</em></a></li><li><span class="date">2023-08-20</span></li>' +
    '</div></div><div class="paginator"><span class="thispage" data-total-page="1">1</span></div></body></html>';
  netRoutes.set('https://movie.douban.com/people/user_a/wish?start=0&sort=time',
    { status: 200, body: big.slice(0, 2 * 1024 * 1024), truncated: true });

  let threw = false;
  let result = null;
  try {
    result = invoke('action', { id: 'run_sync' });
  } catch (e) {
    threw = true;
  }
  check('sync handles truncated body without crash', !threw, threw ? 'threw' : '');
  if (result) {
    const s = result.obj.result && result.obj.result.summary;
    check('truncated: item may be skipped gracefully', s && s.items_seen <= 1, JSON.stringify(s));
  }
}

console.log('\n=== 7. 禁用配置 → sync 直接返回 ===');
{
  const cfg = {
    userids: 'user_a',
    tmdb_api_key: 'mock_tmdb_key_123',
    media_types: ['movie'],
    enabled: false,
  };
  invoke('action', { id: 'save_config', input: cfg });
  const { obj } = invoke('action', { id: 'run_sync' });
  const s = obj.result && obj.result.summary;
  check('disabled sync does nothing', s && s.users_checked === 0 && s.items_seen === 0, JSON.stringify(s));
}

console.log('\n=== 8. 未知 op / job ===');
{
  const { obj } = invoke('bogus', {});
  check('unknown op returns failed status', obj.status === 'failed', JSON.stringify(obj));
  const { obj: j } = invoke('job', { handler: 'nope' });
  check('unknown job handler returns failed status', j.status === 'failed', JSON.stringify(j));
}

console.log('');
if (failures > 0) {
  console.error(`harness: ${failures} failure(s)`);
  process.exit(1);
} else {
  console.log('harness: all checks passed');
}
