<script setup>
import { computed } from 'vue';
import PhoneFrame from './PhoneFrame.vue';
import RichText from './RichText.vue';
import AppIcon from './AppIcon.vue';
import { hero } from '../data/content';
import { productAvailable, useSiteInfo } from '../composables/useSiteInfo';

const info = useSiteInfo();

const iso = computed(() => info.products.find((p) => p.key === 'iso'));
const isoAvailable = computed(() => productAvailable(iso.value, info.ready));
const isoHref = computed(() =>
  iso.value ? iso.value.href : '/download/ProperOS-25.0.0-arm64.iso'
);

const meta = computed(() =>
  hero.meta.map((item, index) =>
    index === 0 ? { ...item, value: isoAvailable.value ? iso.value.size : '待发布' } : item
  )
);
</script>

<template>
  <section class="hero">
    <div class="hero-backdrop" aria-hidden="true">
      <div class="hero-grid"></div>
      <span class="hero-ghost">25</span>
    </div>

    <div class="wrap hero-inner">
      <div class="hero-copy">
        <p class="eyebrow pill">
          <span class="dot"></span>{{ hero.eyebrow }}
          <span class="eyebrow-release mono">{{ info.release }}</span>
        </p>
        <h1>
          {{ hero.title[0] }}<br />
          <em>{{ hero.title[1] }}</em>
        </h1>
        <RichText class="lede" tag="p" :text="hero.lede" />

        <div class="hero-actions">
          <a v-if="isoAvailable" class="btn btn-primary" :href="isoHref" download>
            <AppIcon name="download" />
            {{ hero.primaryCta }}
          </a>
          <RouterLink v-else class="btn btn-primary" :to="{ path: '/', hash: '#download' }">
            <AppIcon name="download" />
            {{ hero.primaryCta }}
          </RouterLink>
          <RouterLink class="btn btn-ghost" :to="{ path: '/', hash: '#start' }">
            {{ hero.secondaryCta }}
            <AppIcon name="arrow-right" />
          </RouterLink>
        </div>

        <ul class="hero-meta">
          <li v-for="item in meta" :key="item.label">
            <strong>{{ item.value }}</strong>
            <span>{{ item.label }}</span>
          </li>
        </ul>
      </div>

      <div class="hero-visual">
        <div class="hero-visual-halo" aria-hidden="true"></div>
        <PhoneFrame
          src="/assets/img/desktop.webp"
          alt="ProperOS 桌面：状态栏显示时间、信号、Wi-Fi 与电量，网格排列应用商店、文件、时钟、欢迎、消息、电话、相机、终端、计算器、设置、音乐，底部为 Dock"
          :eager="true"
        />

        <div class="float-chip chip-a">
          <span class="chip-k">SHELL</span>
          <code>root@properos:~#</code>
        </div>
        <div class="float-chip chip-b">
          <span class="chip-dot"></span>
          <span>Plasma Mobile · KWin Wayland</span>
        </div>

        <div class="boot-card" aria-hidden="true">
          <div class="boot-head">
            <span class="mono">boot.log</span>
            <span class="boot-tag mono">{{ info.release }}</span>
          </div>
          <p v-for="line in hero.bootLog" :key="line.text" class="boot-line">
            <span class="ok">[ {{ line.state }} ]</span>
            <span>{{ line.text }}</span>
          </p>
        </div>
      </div>
    </div>
  </section>
</template>
