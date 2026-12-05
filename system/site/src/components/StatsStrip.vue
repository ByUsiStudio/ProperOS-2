<script setup>
import { stats } from '../data/content';
</script>

<template>
  <div class="strip">
    <div class="wrap strip-inner">
      <div v-for="item in stats" :key="item.value" class="strip-item">
        <b>{{ item.value }}</b>
        <span>{{ item.label }}</span>
      </div>
    </div>
  </div>
</template>
