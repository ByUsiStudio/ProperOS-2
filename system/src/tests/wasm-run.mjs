#!/usr/bin/env node
/* 用 Node 的 WASI 运行 wasm32-wasi 测试二进制（Windows/Linux 均可） */
import { WASI } from 'node:wasi';
import { readFile } from 'node:fs/promises';

const file = process.argv[2];
if (!file) {
  console.error('usage: node wasm-run.mjs <test.wasm>');
  process.exit(2);
}

const wasi = new WASI({ version: 'preview1', args: [], env: {} });
const bytes = await readFile(file);
const module = await WebAssembly.compile(bytes);
const instance = await WebAssembly.instantiate(module, wasi.getImportObject());
process.exit(wasi.start(instance));
