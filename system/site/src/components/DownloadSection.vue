<script setup>
import { computed } from 'vue';
import SectionHead from './SectionHead.vue';
import RichText from './RichText.vue';
import CopyButton from './CopyButton.vue';
import { downloads, downloadFoot } from '../data/content';
import { useSiteInfo } from '../composables/useSiteInfo';

const info = useSiteInfo();

const items = computed(() =>
  downloads.map((item) => {
    const product = info.products.find((p) => p.key === item.key);
    return {
      ...item,
      product: product || { file: '', size: '—', sha: '', href: '#' },
    };
  })
);
</script>

<template>
  <section class="section" id="download">
    <div class="wrap">
      <SectionHead
        eyebrow="下载"
        title="25.0.0 · 2026-11 构建"
        sub="安装镜像、预装磁盘镜像与全部源码。每个产物都附 SHA-256，下载后可立即校验。"
      />

      <div class="dl-grid">
        <article
          v-for="item in items"
          :key="item.key"
          class="dl-card"
          :class="{ 'dl-primary': item.primary }"
        >
          <div class="dl-top">
            <span class="dl-kind">{{ item.kind }}</span>
            <span class="dl-size mono">{{ item.product.size }}</span>
          </div>
          <h3>{{ item.title }}</h3>
          <RichText class="dl-body" tag="p" :text="item.body" />

          <div class="dl-file mono">{{ item.product.file }}</div>
          <div class="hash">
            <code>{{ item.product.sha || '暂无校验值' }}</code>
            <CopyButton :text="item.product.sha" />
          </div>

          <a
            class="btn btn-block"
            :class="item.primary ? 'btn-light' : 'btn-ghost'"
            :href="item.product.href"
            download
          >
            {{ item.cta }}
          </a>
        </article>
      </div>

      <p class="dl-foot"><RichText :text="downloadFoot" /></p>
    </div>
  </section>
</template>
