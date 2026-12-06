<script setup>
import { computed } from 'vue';
import SectionHead from './SectionHead.vue';
import RichText from './RichText.vue';
import CopyButton from './CopyButton.vue';
import { downloads, downloadFoot } from '../data/content';
import { productAvailable, useSiteInfo } from '../composables/useSiteInfo';

const info = useSiteInfo();

const items = computed(() =>
  downloads.map((item) => {
    const product = info.products.find((p) => p.key === item.key) || {
      file: '',
      size: '—',
      sha: '',
      href: '#',
    };
    return {
      ...item,
      product,
      available: productAvailable(product, info.ready),
    };
  })
);

const headTitle = computed(() => `${info.version} · ${info.buildDate} 构建`);
const headSub = computed(
  () =>
    `安装镜像、预装磁盘镜像与全部源码，对应发布标识 ${info.release}。每个产物都附 SHA-256，下载后可用 \`sha256sum -c\` 校验。`
);
</script>

<template>
  <section class="section" id="download">
    <div class="wrap">
      <SectionHead eyebrow="下载" :title="headTitle" :sub="headSub" />

      <div class="dl-grid">
        <article
          v-for="item in items"
          :key="item.key"
          class="dl-card"
          :class="{ 'dl-primary': item.primary }"
        >
          <div class="dl-top">
            <span class="dl-kind">{{ item.kind }}</span>
            <span class="dl-size mono" :class="{ 'is-pending': !item.available }">
              {{ item.available ? item.product.size : '未发布' }}
            </span>
          </div>
          <h3>{{ item.title }}</h3>
          <RichText class="dl-body" tag="p" :text="item.body" />

          <div class="dl-file mono">{{ item.product.file || '文件名待定' }}</div>
          <div class="hash">
            <code>{{ item.product.sha || '暂无校验值' }}</code>
            <CopyButton :text="item.product.sha" />
          </div>

          <p v-if="!item.available" class="dl-note">该产物尚未发布，构建完成后这里会提供下载。</p>
          <a
            v-if="item.available"
            class="btn btn-block"
            :class="item.primary ? 'btn-light' : 'btn-ghost'"
            :href="item.product.href"
            download
          >
            {{ item.cta }}
          </a>
          <button v-else class="btn btn-block btn-ghost" type="button" disabled>
            尚未发布
          </button>
        </article>
      </div>

      <p class="dl-foot"><RichText :text="downloadFoot" /></p>
    </div>
  </section>
</template>
