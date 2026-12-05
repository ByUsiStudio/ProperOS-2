import { onMounted, reactive } from 'vue';
import site from '../../shared/site.json';

const info = reactive({
  version: site.version,
  buildDate: site.buildDate,
  products: site.products.map((p) => ({
    ...p,
    href: '/download/' + p.file,
    exists: false,
  })),
});

let pending = null;

async function load() {
  try {
    const res = await fetch('/api/site-info', { headers: { Accept: 'application/json' } });
    if (!res.ok) return;
    const data = await res.json();
    if (data && Array.isArray(data.products)) Object.assign(info, data);
  } catch {
    /* 静态托管或离线时保留默认值 */
  }
}

/** 运行时优先从 /api/site-info 读取真实产物大小与校验值，失败时使用仓库内默认值。 */
export function useSiteInfo() {
  onMounted(() => {
    if (!pending) pending = load();
  });

  return info;
}
