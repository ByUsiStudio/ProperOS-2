<script setup>
import { computed } from 'vue';
import { productAvailable, useSiteInfo } from '../composables/useSiteInfo';

const info = useSiteInfo();
const iso = computed(() => info.products.find((p) => p.key === 'iso'));
const isoAvailable = computed(() => productAvailable(iso.value, info.ready));
const isoHref = computed(() => (iso.value ? iso.value.href : '/download/ProperOS-25.0.0-arm64.iso'));
const isoSize = computed(() => (isoAvailable.value ? iso.value.size : '安装镜像'));
</script>

<template>
  <section class="cta-band" data-dark>
    <div class="wrap cta-inner">
      <div class="cta-copy">
        <h2>把设备变成一台真正的 Linux 机器</h2>
        <p>{{ isoSize }}，四步安装，重启即进 Plasma Mobile 6.3.6。</p>
      </div>
      <div class="cta-actions">
        <a v-if="isoAvailable" class="btn btn-light" :href="isoHref" download>下载 ISO</a>
        <RouterLink v-else class="btn btn-light" :to="{ path: '/', hash: '#download' }">
          查看下载
        </RouterLink>
        <RouterLink class="btn btn-outline-light" :to="{ path: '/', hash: '#download' }">
          全部产物
        </RouterLink>
      </div>
    </div>
  </section>
</template>
