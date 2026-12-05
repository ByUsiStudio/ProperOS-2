<script setup>
import { computed } from 'vue';
import { useSiteInfo } from '../composables/useSiteInfo';

const info = useSiteInfo();
const isoHref = computed(() => {
  const iso = info.products.find((p) => p.key === 'iso');
  return iso ? iso.href : '/download/ProperOS-25.0.0-arm64.iso';
});
</script>

<template>
  <section class="cta-band" data-dark>
    <div class="wrap cta-inner">
      <div class="cta-copy">
        <h2>把设备变成一台真正的 Linux 机器</h2>
        <p>769 MB，四步安装，重启即进 Plasma Mobile。</p>
      </div>
      <div class="cta-actions">
        <a class="btn btn-light" :href="isoHref" download>下载 ISO</a>
        <RouterLink class="btn btn-outline-light" :to="{ path: '/', hash: '#download' }">
          全部产物
        </RouterLink>
      </div>
    </div>
  </section>
</template>
