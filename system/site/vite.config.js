import path from 'node:path';
import fs from 'node:fs';
import { fileURLToPath } from 'node:url';
import { defineConfig } from 'vite';
import vue from '@vitejs/plugin-vue';
import { collect, findProduct, productPath } from './server/site-info.js';

const ROOT = path.dirname(fileURLToPath(import.meta.url));

/**
 * 开发服务器里直接提供产物信息与下载接口，
 * 这样 `npm run dev` 单进程即可覆盖生产 Express 的全部接口。
 */
function devApi() {
  return {
    name: 'properos-dev-api',
    configureServer(server) {
      server.middlewares.use((req, res, next) => {
        const url = (req.url || '').split('?')[0];

        if (url === '/api/site-info') {
          res.setHeader('Content-Type', 'application/json; charset=utf-8');
          res.setHeader('Cache-Control', 'no-store');
          res.end(JSON.stringify(collect()));
          return;
        }

        if (url === '/healthz') {
          res.setHeader('Content-Type', 'application/json; charset=utf-8');
          res.end(JSON.stringify({ ok: true, version: collect().version }));
          return;
        }

        if (url.startsWith('/download/')) {
          const file = decodeURIComponent(url.slice('/download/'.length));
          const item = findProduct(file);
          const abs = item ? productPath(item.file) : null;
          if (!item || !fs.existsSync(abs)) {
            res.statusCode = 404;
            res.setHeader('Content-Type', 'text/plain; charset=utf-8');
            res.end(item ? '产物尚未发布到服务器：' + item.file : '未找到该产物');
            return;
          }
          res.setHeader('Content-Type', 'application/octet-stream');
          res.setHeader('Content-Disposition', `attachment; filename="${item.file}"`);
          fs.createReadStream(abs).pipe(res);
          return;
        }

        next();
      });
    },
  };
}

/** 静态托管时把 404 回退到 SPA 入口（GitHub Pages / 对象存储常见做法）。 */
function spaFallback() {
  return {
    name: 'properos-spa-fallback',
    apply: 'build',
    closeBundle() {
      const index = path.join(ROOT, 'dist-site/index.html');
      if (fs.existsSync(index)) {
        fs.copyFileSync(index, path.join(ROOT, 'dist-site/404.html'));
      }
    },
  };
}

export default defineConfig({
  plugins: [vue(), devApi(), spaFallback()],
  resolve: {
    alias: { '@': path.resolve(ROOT, 'src') },
  },
  build: {
    outDir: 'dist-site',
    emptyOutDir: true,
    assetsDir: 'assets',
  },
  server: {
    port: 5173,
  },
});
