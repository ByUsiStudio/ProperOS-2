<script setup>
import { computed } from 'vue';
import BrandMark from './BrandMark.vue';
import { footerColumns } from '../data/content';
import { useSiteInfo } from '../composables/useSiteInfo';

const info = useSiteInfo();
const year = computed(() => new Date().getFullYear());

function downloadHref(key) {
  const product = info.products.find((p) => p.key === key);
  return product ? product.href : '#download';
}
</script>

<template>
  <footer class="site-footer" data-dark>
    <div class="wrap footer-top">
      <div class="foot-brand">
        <RouterLink class="brand" to="/" aria-label="ProperOS 首页">
          <BrandMark :size="30" />
          <span class="brand-text">ProperOS</span>
        </RouterLink>
        <p>面向 ARM64 移动设备的 Linux 发行版。<br />ByUsi Studio · 北啊呢</p>
        <div class="foot-badges">
          <span class="badge">GPL-2.0</span>
          <span class="badge">Linux 7.3.6</span>
          <span class="badge">aarch64</span>
        </div>
      </div>

      <div v-for="column in footerColumns" :key="column.title" class="foot-col">
        <h4>{{ column.title }}</h4>
        <template v-for="link in column.links" :key="link.label">
          <RouterLink v-if="link.to" :to="link.to">{{ link.label }}</RouterLink>
          <a v-else-if="link.download" :href="downloadHref(link.download)" download>{{ link.label }}</a>
          <a
            v-else
            :href="link.href"
            :target="link.external ? '_blank' : undefined"
            :rel="link.external ? 'noopener' : undefined"
          >
            {{ link.label }}
          </a>
        </template>
      </div>
    </div>

    <div class="wrap footer-bottom">
      <span>© {{ year }} ByUsi Studio · ProperOS {{ info.version }} · Two Dot Five</span>
      <span>
        发布标识 <b class="foot-release mono">{{ info.release }}</b> · 应用包前缀
        <code>miao.byusistudio</code>
      </span>
    </div>
  </footer>
</template>
