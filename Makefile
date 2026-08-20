# DIAN115 豆瓣想看自动订阅 — 构建/验证/测试/打包

CLANG  = .toolchain/bin/clang
CFLAGS = --target=wasm32-unknown-unknown -O2 -nostdlib -fno-builtin -ffreestanding
LDFLAGS = -Wl,--no-entry -Wl,--export-memory \
          -Wl,--export=dian115_alloc -Wl,--export=dian115_invoke \
          -Wl,--max-memory=33554432 \
          -Wl,--allow-undefined-file=src/imports.txt \
          -Wl,--stack-first

SRC = src/abi.c src/buf.c src/str.c src/json.c src/douban.c \
      src/config.c src/kv.c src/net.c src/tmdb.c src/subscribe.c src/sync.c src/ops.c

DIST = dist/plugin.wasm

.PHONY: all build verify test pack clean

all: build

build:
	mkdir -p dist
	$(CLANG) $(CFLAGS) $(LDFLAGS) -o $(DIST) $(SRC)
	@echo "=== built $(DIST) ==="

verify:
	node test/verify.mjs

test:
	node test/harness.mjs

pack: build
	python3 packaging/build_integrity.py

clean:
	rm -rf dist/*.wasm dist/*.json dist/*.d115p
