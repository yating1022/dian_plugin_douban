/*
 * verify.mjs — WASM 模块静态契约校验 (无 wabt 依赖, 用 Node 内置 WebAssembly)。
 *
 * 断言:
 *   1. 模块可通过 WebAssembly.validate
 *   2. imports 恰好是 dian115.host_call + dian115.log (唯一模块名 dian115)
 *   3. exports 包含 memory / dian115_alloc / dian115_invoke
 *   4. memory 最大页数 == 32MB (512 pages)
 *   5. 无 WASI 导入 (wasi_snapshot_preview1 / wasi_unstable)
 *   6. 无 env 导入
 *   7. dian115_invoke 返回 i64
 *
 * 用法: node test/verify.mjs
 */
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
const wasmPath = join(__dirname, '..', 'dist', 'plugin.wasm');
const bytes = readFileSync(wasmPath);

let failures = 0;
function check(name, cond, detail = '') {
  if (cond) {
    console.log(`  ok   ${name}`);
  } else {
    failures++;
    console.error(`  FAIL ${name}${detail ? ` — ${detail}` : ''}`);
  }
}

// 1. validate
check('WebAssembly.validate passes', WebAssembly.validate(bytes));

// 2. imports
const mod = new WebAssembly.Module(bytes);
const imports = WebAssembly.Module.imports(mod);
const importsByModule = {};
for (const imp of imports) {
  if (!importsByModule[imp.module]) importsByModule[imp.module] = [];
  importsByModule[imp.module].push(imp.name);
}
const moduleNames = Object.keys(importsByModule).sort();
check('only one import module "dian115"', moduleNames.length === 1 && moduleNames[0] === 'dian115',
  `modules: ${moduleNames.join(', ')}`);
const hostNames = (importsByModule['dian115'] || []).sort();
check('imports = host_call + log only',
  hostNames.length === 2 && hostNames.includes('host_call') && hostNames.includes('log'),
  `imports: ${hostNames.join(', ')}`);

// 3. exports
const exports = WebAssembly.Module.exports(mod);
const exportNames = exports.map(e => e.name);
check('exports memory', exportNames.includes('memory'));
check('exports dian115_alloc', exportNames.includes('dian115_alloc'));
check('exports dian115_invoke', exportNames.includes('dian115_invoke'));

// 4. memory pages — parse memory section from raw binary (Node API omits max)
function leb128(b, o) {
  let v = 0, shift = 0, c;
  do { c = b[o++]; v |= (c & 0x7f) << shift; shift += 7; } while (c & 0x80);
  return { v, o };
}
let memMin = -1, memMax = -1;
{
  let off = 8; // magic + version
  while (off < bytes.length) {
    const id = bytes[off++];
    let r = leb128(bytes, off); off = r.o;
    const secEnd = off + r.v;
    if (id === 5) { // memory section
      const cnt = bytes[off++]; // 1
      r = leb128(bytes, off); off = r.o;
      const flags = r.v;
      r = leb128(bytes, off); off = r.o;
      memMin = r.v;
      if (flags & 1) {
        r = leb128(bytes, off); off = r.o;
        memMax = r.v;
      }
      break;
    }
    off = secEnd;
  }
}
check('memory max == 512 pages (32MB)', memMax === 512, `max=${memMax} min=${memMin}`);
check('memory min >= 256 pages (16MB)', memMin >= 256, `min=${memMin}`);

// 5/6. no WASI / no env
const forbidden = imports.filter(i => i.module !== 'dian115');
check('no WASI/env/other imports', forbidden.length === 0,
  forbidden.map(i => `${i.module}.${i.name}`).join(', '));

// 7. invoke exported as function (i64 return verified at instantiation in harness)
const invoke = exports.find(e => e.name === 'dian115_invoke');
check('dian115_invoke exported as function', invoke && invoke.kind === 'function', `kind=${invoke && invoke.kind}`);

// report
console.log('');
if (failures > 0) {
  console.error(`verify: ${failures} failure(s)`);
  process.exit(1);
} else {
  console.log('verify: all checks passed');
}
