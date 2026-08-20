#!/usr/bin/env python3
"""
build_integrity.py — 构建 DIAN115 插件包 (dist/dian_plugin_douban.d115p)。

流程:
  1. 从项目根目录收集载荷文件:
       manifest.json
       ui/schema.json        (声明式 UI, manifest.ui.schema 指向它)
       runtime/plugin.wasm   (WASM 运行时, manifest.runtime.entry 指向它)
       README.md             (建议的面向管理员说明, 不参与签名覆盖检查)
  2. 对每个载荷计算 sha256 + 解压后字节数 → integrity.json
     (paths 按 UTF-8 字节序升序; sha256 为小写 64 位 hex; 不含自身与 signature.json)
  3. (可选) 用 Ed25519 私钥对
       DIAN115-PLUGIN-PACKAGE-V1\0 JCS(manifest.json)\0 JCS(integrity.json)
       签名 → signature.json (RFC 8785 JCS)。
     无私钥时写入占位 signature.json (installer 会拒绝, 仅用于本地分发)。
  4. 打包成 ZIP → dist/dian_plugin_douban.d115p

用法:
  python3 packaging/build_integrity.py                     # 只生成 integrity.json + 占位 signature
  python3 packaging/build_integrity.py --key priv.pem     # 生成真实 Ed25519 签名
  python3 packaging/build_integrity.py --no-zip           # 只生成元文件, 不打 ZIP
"""
import argparse
import base64
import hashlib
import json
import os
import shutil
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DIST = ROOT / "dist"
PACKAGE = DIST / "dian_plugin_douban.d115p"

# 载荷: (包内路径, 源文件相对 ROOT 的路径, 是否必须)
# 注意顺序无关, integrity 会按 path 字节序重排。
PAYLOADS = [
    ("manifest.json", "manifest.json", True),
    ("ui/schema.json", "ui.schema.json", True),
    ("runtime/plugin.wasm", "dist/plugin.wasm", True),
    ("README.md", "README.md", False),
]

JCS_PREFIX = b"DIAN115-PLUGIN-PACKAGE-V1\x00"


def jcs(obj) -> bytes:
    """RFC 8785 简化实现: 键升序、不转义非 ASCII、数字不细调 (本包无浮点)。"""
    if isinstance(obj, dict):
        items = "".join(
            f'{json.dumps(k, ensure_ascii=False)}:{jcs(v).decode("utf-8")},'
            for k, v in sorted(obj.items())
        )
        return ("{" + items[:-1] + "}").encode("utf-8") if items else b"{}"
    if isinstance(obj, list):
        return ("[" + ",".join(jcs(v).decode("utf-8") for v in obj) + "]").encode("utf-8")
    if isinstance(obj, str):
        return json.dumps(obj, ensure_ascii=False).encode("utf-8")
    if isinstance(obj, bool):
        return b"true" if obj else b"false"
    if isinstance(obj, (int, float)):
        # 整数直接输出; float 只允许整数值 (JCS 要求无小数, 本包只用 int)
        return repr(int(obj)).encode("utf-8")
    if obj is None:
        return b"null"
    raise TypeError(f"unsupported type: {type(obj)}")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def load_json(path: Path):
    with open(path, "rb") as f:
        return json.load(f)


def build_package(include_readme: bool) -> tuple[dict, dict]:
    """返回 (integrity_obj, file_blobs: {path: bytes})。"""
    files = []
    blobs = {}
    for pkg_path, src_rel, required in PAYLOADS:
        if not required and not include_readme:
            continue
        src = ROOT / src_rel
        if not src.exists():
            if required:
                print(f"error: missing required payload {src_rel}", file=sys.stderr)
                sys.exit(1)
            continue
        data = src.read_bytes()
        blobs[pkg_path] = data
        files.append({
            "path": pkg_path,
            "size": len(data),
            "sha256": sha256_bytes(data),
        })
    # integrity.schema.json: paths 按 UTF-8 字节序升序
    files.sort(key=lambda f: f["path"].encode("utf-8"))
    integrity = {
        "schema_version": 1,
        "algorithm": "sha256",
        "files": files,
    }
    return integrity, blobs


def write_json(path: Path, obj: dict):
    with open(path, "w", encoding="utf-8") as f:
        json.dump(obj, f, ensure_ascii=False, indent=2, sort_keys=False)
        f.write("\n")


def sign(manifest: dict, integrity: dict, key_path: str) -> dict:
    from cryptography.hazmat.primitives.asymmetric.ed25519 import (
        Ed25519PrivateKey,
        Ed25519PublicKey,
    )
    from cryptography.hazmat.primitives import serialization, hashes

    with open(key_path, "rb") as f:
        key = serialization.load_pem_private_key(f.read(), password=None)
    if not isinstance(key, Ed25519PrivateKey):
        print("error: key must be Ed25519", file=sys.stderr)
        sys.exit(1)

    pub = key.public_key()
    raw_pub = pub.public_bytes(
        serialization.Encoding.Raw,
        serialization.PublicFormat.Raw,
    )
    sig_input = JCS_PREFIX + jcs(manifest) + b"\x00" + jcs(integrity)
    sig = key.sign(sig_input)

    key_id = "ed25519:" + base64.urlsafe_b64encode(
        hashlib.sha256(raw_pub).digest()
    ).rstrip(b"=").decode("ascii")
    return {
        "$schema": "https://dian115.example/schemas/plugin-signature-v1.json",
        "schema_version": 1,
        "algorithm": "Ed25519",
        "canonicalization": "RFC8785-JCS",
        "domain": "DIAN115-PLUGIN-PACKAGE-V1",
        "key_id": key_id,
        "public_key": base64.urlsafe_b64encode(raw_pub).rstrip(b"=").decode("ascii"),
        "signature": base64.urlsafe_b64encode(sig).rstrip(b"=").decode("ascii"),
    }


def main():
    ap = argparse.ArgumentParser(description="Build DIAN115 plugin package")
    ap.add_argument("--key", default=None, help="Ed25519 PEM 私钥路径; 缺省生成占位签名")
    ap.add_argument("--no-zip", action="store_true", help="只生成元文件, 不打 ZIP")
    args = ap.parse_args()

    manifest = load_json(ROOT / "manifest.json")
    include_readme = (ROOT / "README.md").exists()

    integrity, blobs = build_package(include_readme)
    DIST.mkdir(exist_ok=True)

    # 校验 manifest 引用的包内路径与 integrity 一致
    for ref in (manifest.get("runtime", {}).get("entry"),
                manifest.get("ui", {}).get("schema")):
        if ref and ref not in blobs:
            print(f"error: manifest references {ref!r} but not in payload set", file=sys.stderr)
            sys.exit(1)

    write_json(DIST / "integrity.json", integrity)

    if args.key:
        sig = sign(manifest, integrity, args.key)
        # 校验 key_id 与 manifest.publisher.key_id 一致
        want = manifest.get("publisher", {}).get("key_id")
        if want and want != sig["key_id"]:
            print(f"error: key_id {sig['key_id']} != manifest.publisher.key_id {want}",
                  file=sys.stderr)
            sys.exit(1)
        write_json(DIST / "signature.json", sig)
        print(f"signed with key_id {sig['key_id']}")
    else:
        write_json(DIST / "signature.json", {
            "$schema": "https://dian115.example/schemas/plugin-signature-v1.json",
            "schema_version": 1,
            "algorithm": "Ed25519",
            "canonicalization": "RFC8785-JCS",
            "domain": "DIAN115-PLUGIN-PACKAGE-V1",
            "key_id": "ed25519:PLACEHOLDER",
            "public_key": "",
            "signature": "",
            "note": "占位签名: 用 --key 提供真实 Ed25519 私钥后重新打包",
        })
        print("signature.json: PLACEHOLDER (unsigned; installer 会拒绝)")

    if args.no_zip:
        print("integrity.json + signature.json written (no zip)")
        return

    # 打 ZIP: 除 integrity.json / signature.json 外, 成员必须与 files 完全一致
    if PACKAGE.exists():
        PACKAGE.unlink()
    with zipfile.ZipFile(PACKAGE, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("manifest.json", blobs["manifest.json"])
        z.writestr("integrity.json", json.dumps(integrity, ensure_ascii=False).encode("utf-8"))
        z.writestr("signature.json", (DIST / "signature.json").read_bytes())
        for pkg_path, data in blobs.items():
            if pkg_path == "manifest.json":
                continue
            z.writestr(pkg_path, data)
    print(f"wrote {PACKAGE} ({PACKAGE.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
