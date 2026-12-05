import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, '..');

/** 站点元信息与可下载产物（产物默认放在站点根目录的 dist/） */
const site = JSON.parse(fs.readFileSync(path.join(ROOT, 'shared/site.json'), 'utf8'));

export const VERSION = site.version;
export const BUILD_DATE = site.buildDate;
export const DL_DIR = process.env.DL_DIR || path.join(ROOT, 'dist');
export const PRODUCTS = site.products;

function humanSize(bytes) {
  const mb = bytes / (1024 * 1024);
  if (mb >= 1024) return (mb / 1024).toFixed(1) + ' GB';
  return Math.round(mb) + ' MB';
}

function readSha(file) {
  try {
    return fs.readFileSync(file + '.sha256', 'utf8').trim().split(/\s+/)[0];
  } catch {
    return null;
  }
}

/** 读取真实产物的大小与校验值，读不到时退回配置值 */
export function collect() {
  const products = PRODUCTS.map((p) => {
    const abs = path.join(DL_DIR, p.file);
    let realSize = null;
    try {
      realSize = fs.statSync(abs).size;
    } catch {
      /* 产物不在本机：保留配置里的值 */
    }
    return {
      key: p.key,
      file: p.file,
      href: '/download/' + p.file,
      exists: realSize !== null,
      size: realSize !== null ? humanSize(realSize) : p.size,
      sha: readSha(abs) || p.sha,
    };
  });

  return { version: VERSION, buildDate: BUILD_DATE, products };
}

export function findProduct(file) {
  return PRODUCTS.find((p) => p.file === file) || null;
}

export function productPath(file) {
  return path.join(DL_DIR, file);
}
