import { onMounted, reactive } from 'vue';
import site from '../../shared/site.json';

const info = reactive({
  version: site.version,
  release: site.release || site.version,
  buildDate: site.buildDate,
  products: site.products.map((p) => ({
    ...p,
    href: '/download/' + p.file,
    exists: false,
  })),
  /** 接口成功返回过产物信息后为 true，用于区分“未发布”与“静态托管未知”。 */
  ready: false,
});

let pending = null;

async function load() {
  try {
    const res = await fetch('/api/site-info', { headers: { Accept: 'application/json' } });
    if (!res.ok) return;
    const data = await res.json();
    if (data && Array.isArray(data.products)) {
      Object.assign(info, data);
      info.ready = true;
    }
  } catch {
    /* 静态托管或离线时保留默认值 */
  }
}

/**
 * 判断产物当前是否可下载。
 * 接口可用时以服务端 exists 为准；纯静态托管时退回到配置里的大小推断。
 */
export function productAvailable(product, ready = false) {
  if (!product) return false;
  if (ready) return product.exists !== false;
  const size = product.size || '';
  return Boolean(size) && size !== '0 KB' && size !== '—';
}

/** 运行时优先从 /api/site-info 读取真实产物大小与校验值，失败时使用仓库内默认值。 */
export function useSiteInfo() {
  onMounted(() => {
    if (!pending) pending = load();
  });

  return info;
}
