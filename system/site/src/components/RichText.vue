<script setup>
import { computed } from 'vue';

const props = defineProps({
  text: { type: String, default: '' },
  tag: { type: String, default: 'span' },
});

const parts = computed(() =>
  props.text
    .split(/(`[^`]+`)/g)
    .filter(Boolean)
    .map((raw, index) =>
      raw.startsWith('`') && raw.endsWith('`')
        ? { code: raw.slice(1, -1), index }
        : { text: raw, index }
    )
);
</script>

<template>
  <component :is="tag">
    <template v-for="part in parts" :key="part.index">
      <code v-if="'code' in part">{{ part.code }}</code>
      <template v-else>{{ part.text }}</template>
    </template>
  </component>
</template>
