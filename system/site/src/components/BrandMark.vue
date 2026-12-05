<script setup>
defineProps({
  size: { type: Number, default: 30 },
});
</script>

<template>
  <span class="brand-mark" :style="{ width: size + 'px', height: size + 'px' }" aria-hidden="true">
    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round">
      <rect x="4" y="4" width="16" height="16" rx="4"></rect>
      <rect x="9" y="9" width="6" height="6" rx="1.5" fill="currentColor" stroke="none"></rect>
      <path d="M9 1.5v2.5M15 1.5v2.5M9 20v2.5M15 20v2.5M1.5 9H4M1.5 15H4M20 9h2.5M20 15h2.5"></path>
    </svg>
  </span>
</template>
