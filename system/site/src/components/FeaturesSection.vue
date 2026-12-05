<script setup>
import SectionHead from './SectionHead.vue';
import AppIcon from './AppIcon.vue';
import RichText from './RichText.vue';
import { features } from '../data/content';
</script>

<template>
  <section class="section" id="features">
    <div class="wrap">
      <SectionHead
        eyebrow="独特之处"
        title="不是一个壳，是一台完整的系统"
        sub="从引导到桌面、从包管理到终端，每一层都由仓库内的代码实现，可复现、可替换、可审计。"
      />

      <div class="cards">
        <article
          v-for="feature in features"
          :key="feature.id"
          v-reveal
          class="feature"
          :class="`feature--${feature.size}`"
        >
          <template v-if="feature.size === 'wide'">
            <div class="feature-wide-left">
              <div class="feature-top">
                <div class="card-ico"><AppIcon :name="feature.icon" /></div>
                <span class="feature-id mono">{{ feature.id }}</span>
              </div>
              <h3>{{ feature.title }}</h3>
            </div>
            <div class="feature-wide-right">
              <RichText class="feature-body" tag="p" :text="feature.body" />
              <ul class="ticks">
                <li v-for="tick in feature.ticks" :key="tick"><RichText :text="tick" /></li>
              </ul>
            </div>
          </template>

          <template v-else>
            <div class="feature-top">
              <div class="card-ico"><AppIcon :name="feature.icon" /></div>
              <span class="feature-id mono">{{ feature.id }}</span>
            </div>
            <h3>{{ feature.title }}</h3>
            <RichText class="feature-body" tag="p" :text="feature.body" />
            <ul class="ticks">
              <li v-for="tick in feature.ticks" :key="tick"><RichText :text="tick" /></li>
            </ul>

            <div v-if="feature.terminal" class="mini-term-wrap">
              <div class="mini-term">
                <div class="mini-term-head">
                  <span class="mono">root@properos</span>
                  <span class="term-lights" aria-hidden="true"><i></i><i></i><i></i></span>
                </div>
                <div
                  v-for="(line, index) in feature.terminal"
                  :key="index"
                  class="term-line"
                  :class="line.type"
                >
                  <span v-if="line.type === 'prompt'" class="prompt">root@properos:~#</span>
                  <span>{{ line.text }}</span>
                </div>
              </div>
            </div>
          </template>
        </article>
      </div>
    </div>
  </section>
</template>
