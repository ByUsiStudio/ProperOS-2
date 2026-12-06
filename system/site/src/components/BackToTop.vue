<script setup>
import { onBeforeUnmount, onMounted, ref } from 'vue';
import AppIcon from './AppIcon.vue';

const visible = ref(false);

function onScroll() {
  visible.value = window.scrollY > 900;
}

function toTop() {
  const reduce = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  window.scrollTo({ top: 0, behavior: reduce ? 'auto' : 'smooth' });
}

onMounted(() => {
  onScroll();
  window.addEventListener('scroll', onScroll, { passive: true });
});

onBeforeUnmount(() => window.removeEventListener('scroll', onScroll));
</script>

<template>
  <Transition name="to-top">
    <button v-show="visible" class="to-top" type="button" aria-label="回到顶部" @click="toTop">
      <AppIcon name="arrow-right" />
    </button>
  </Transition>
</template>
