<script setup>
import { computed } from 'vue';
import { icons } from '../icons';

const props = defineProps({
  name: { type: String, required: true },
});

const markup = computed(() => icons[props.name] || '');
</script>

<template>
  <svg
    class="app-icon"
    viewBox="0 0 24 24"
    fill="none"
    stroke="currentColor"
    stroke-width="1.7"
    stroke-linecap="round"
    stroke-linejoin="round"
    aria-hidden="true"
    v-html="markup"
  />
</template>
