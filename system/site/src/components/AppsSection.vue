<script setup>
import SectionHead from './SectionHead.vue';
import { apps } from '../data/content';
</script>

<template>
  <section class="section section-tint" id="apps">
    <div class="wrap">
      <SectionHead
        eyebrow="系统应用"
        title="11 个应用，没有一行假数据"
        sub="电量来自 `/sys/class/power_supply`，内存在 `/proc/meminfo`，可用空间走 `statvfs`，Wi-Fi 由 `nmcli` 驱动，相机走 V4L2——截图里的每个数字都是当时读到的真实值。"
      />

      <div class="app-grid">
        <figure v-for="(app, index) in apps" :key="app.title" v-reveal class="app-card">
          <div class="app-shot">
            <img :src="app.image" :alt="app.alt" width="720" height="1280" loading="lazy" />
            <span class="app-index mono">{{ String(index + 1).padStart(2, '0') }}</span>
          </div>
          <figcaption>
            <b>{{ app.title }}</b>
            <span>{{ app.meta }}</span>
          </figcaption>
        </figure>
      </div>
    </div>
  </section>
</template>
