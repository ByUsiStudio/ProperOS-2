import path from 'node:path';
import fs from 'node:fs';
import { fileURLToPath } from 'node:url';
import express from 'express';
import compression from 'compression';
import { collect, DL_DIR, findProduct, productPath, VERSION } from './server/site-info.js';

/*
 * ProperOS 25.0.0 官网服务
 *
 *   npm run build && npm start        → http://127.0.0.1:3000
 *   PORT=8080 npm start               → 换端口
 *   DL_DIR=/srv/properos/dist npm start → 指定产物目录（默认站点根目录 dist/）
 *
 * 前端由 Vite 构建到 dist-site/，这里只负责静态托管、产物信息接口与下载。
 */

const HERE = path.dirname(fileURLToPath(import.meta.url));
const SITE_DIR = path.join(HERE, 'dist-site');
const INDEX_FILE = path.join(SITE_DIR, 'index.html');

const app = express();
const PORT = Number(process.env.PORT || 3000);
const HOST = process.env.HOST || '0.0.0.0';

app.disable('x-powered-by');

app.use(compression());
app.use((req, res, next) => {
  res.setHeader('X-Content-Type-Options', 'nosniff');
  res.setHeader('Referrer-Policy', 'strict-origin-when-cross-origin');
  next();
});

/* 产物信息：真实大小、校验值与是否存在 */
app.get('/api/site-info', (req, res) => {
  res.setHeader('Cache-Control', 'no-store');
  res.json(collect());
});

app.get('/healthz', (req, res) => {
  res.json({ ok: true, version: VERSION });
});

/* 下载：只允许清单里登记过的文件名，防止路径穿越 */
app.get('/download/:file', (req, res) => {
  const item = findProduct(req.params.file);
  if (!item) return res.status(404).type('text/plain; charset=utf-8').send('未找到该产物');

  const abs = productPath(item.file);
  if (!fs.existsSync(abs)) {
    return res
      .status(404)
      .type('text/plain; charset=utf-8')
      .send('产物尚未发布到服务器：' + item.file);
  }
  res.download(abs, item.file);
});

/* 静态资源：文件名带哈希，长缓存；页面入口不缓存 */
app.use(
  '/assets',
  express.static(path.join(SITE_DIR, 'assets'), {
    maxAge: '30d',
    immutable: true,
    etag: true,
    index: false,
  })
);

app.use(
  express.static(SITE_DIR, {
    maxAge: 0,
    etag: true,
    index: false,
  })
);

/* SPA 回退：/account 等前端路由交给 index.html */
app.get('*', (req, res, next) => {
  if (path.extname(req.path)) return next();
  if (!fs.existsSync(INDEX_FILE)) {
    return res
      .status(503)
      .type('text/plain; charset=utf-8')
      .send('站点尚未构建，请先执行：npm run build');
  }
  res.setHeader('Cache-Control', 'no-cache');
  res.sendFile(INDEX_FILE);
});

app.use((req, res) => {
  res.status(404).type('text/plain; charset=utf-8').send('404 · 页面不存在\n返回首页：/');
});

app.listen(PORT, HOST, () => {
  const info = collect();
  const listed = info.products
    .map((p) => `  ${p.file}  ${p.size}${p.exists ? '' : '（未就位）'}`)
    .join('\n');
  console.log(`ProperOS ${VERSION} 官网已启动：http://127.0.0.1:${PORT}`);
  if (!fs.existsSync(INDEX_FILE)) {
    console.log('提示：dist-site/ 不存在，请先运行 npm run build');
  }
  console.log('产物目录：' + DL_DIR);
  console.log(listed);
});
