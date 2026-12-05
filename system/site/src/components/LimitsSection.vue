<script setup>
import SectionHead from './SectionHead.vue';
import RichText from './RichText.vue';
import { limits } from '../data/content';
</script>

<template>
  <section class="section" id="limits">
    <div class="wrap wrap-narrow">
      <SectionHead
        eyebrow="边界"
        title="已知限制，写在明面上"
        sub="下面这些是当前版本的真实状态，以及对应的处理方式。"
      />

      <div class="limits">
        <article
          v-for="limit in limits"
          :key="limit.no"
          class="limit"
          :class="{ 'limit-wide': limit.wide }"
        >
          <span class="limit-no mono">{{ limit.no }}</span>
          <div>
            <b>{{ limit.title }}</b>
            <RichText tag="p" :text="limit.body" />
          </div>
        </article>
      </div>
    </div>
  </section>
</template>
