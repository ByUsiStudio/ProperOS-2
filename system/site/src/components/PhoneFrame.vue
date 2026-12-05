<script setup>
defineProps({
  src: { type: String, default: '' },
  alt: { type: String, default: '' },
  width: { type: Number, default: 720 },
  height: { type: Number, default: 1280 },
  small: { type: Boolean, default: false },
  eager: { type: Boolean, default: false },
});
</script>

<template>
  <div class="phone" :class="{ 'phone-sm': small }">
    <div class="phone-screen">
      <slot>
        <img
          v-if="src"
          :src="src"
          :alt="alt"
          :width="width"
          :height="height"
          :loading="eager ? 'eager' : 'lazy'"
          :fetchpriority="eager ? 'high' : 'auto'"
        />
      </slot>
    </div>
  </div>
</template>
