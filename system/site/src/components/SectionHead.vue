<script setup>
import RichText from './RichText.vue';

defineProps({
  eyebrow: { type: String, default: '' },
  title: { type: String, required: true },
  sub: { type: String, default: '' },
  light: { type: Boolean, default: false },
});
</script>

<template>
  <header class="sec-head" :class="{ 'sec-head-light': light }">
    <p v-if="eyebrow" class="eyebrow"><span class="eyebrow-line"></span>{{ eyebrow }}</p>
    <h2 class="sec-title">{{ title }}</h2>
    <p v-if="sub" class="sec-sub"><RichText :text="sub" /></p>
  </header>
</template>
