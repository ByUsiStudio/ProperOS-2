<script setup>
import { onBeforeUnmount, ref } from 'vue';

const props = defineProps({
  text: { type: String, default: '' },
  label: { type: String, default: '复制' },
  disabled: { type: Boolean, default: false },
});

const state = ref('idle');
let timer = 0;

function legacyCopy(value) {
  const area = document.createElement('textarea');
  area.value = value;
  area.setAttribute('readonly', '');
  area.style.position = 'fixed';
  area.style.top = '-1000px';
  area.style.opacity = '0';
  document.body.appendChild(area);
  area.select();
  let ok = false;
  try {
    ok = document.execCommand('copy');
  } catch {
    ok = false;
  }
  document.body.removeChild(area);
  return ok;
}

function done(ok) {
  state.value = ok ? 'done' : 'fail';
  clearTimeout(timer);
  timer = setTimeout(() => {
    state.value = 'idle';
  }, 1600);
}

async function copy() {
  const value = props.text;
  if (!value || props.disabled) return;
  if (navigator.clipboard && window.isSecureContext) {
    try {
      await navigator.clipboard.writeText(value);
      done(true);
      return;
    } catch {
      done(legacyCopy(value));
      return;
    }
  }
  done(legacyCopy(value));
}

onBeforeUnmount(() => clearTimeout(timer));
</script>

<template>
  <button
    type="button"
    class="copy"
    :class="{ 'is-done': state === 'done' }"
    :disabled="disabled || !text"
    @click="copy"
  >
    {{ state === 'done' ? '已复制' : state === 'fail' ? '复制失败' : label }}
  </button>
</template>
