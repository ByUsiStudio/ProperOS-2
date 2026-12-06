<script setup>
import { nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue';
import { useRoute } from 'vue-router';
import BrandMark from './BrandMark.vue';
import { nav } from '../data/content';
import { useSiteInfo } from '../composables/useSiteInfo';

const route = useRoute();
const info = useSiteInfo();
const menuOpen = ref(false);
const scrolled = ref(false);
const onDark = ref(false);
const activeSection = ref('');
const headerEl = ref(null);
const sections = nav.filter((item) => item.section).map((item) => item.section);

function closeMenu() {
  menuOpen.value = false;
}

function update() {
  scrolled.value = window.scrollY > 8;

  if (menuOpen.value && window.innerWidth > 900) closeMenu();

  const mid = 34;
  onDark.value = Array.from(document.querySelectorAll('[data-dark]')).some((zone) => {
    const rect = zone.getBoundingClientRect();
    return rect.top <= mid && rect.bottom >= mid;
  });

  const offset = 150;
  let current = '';
  for (const id of sections) {
    const el = document.getElementById(id);
    if (!el) continue;
    const rect = el.getBoundingClientRect();
    if (rect.top <= offset && rect.bottom > offset) current = id;
  }
  activeSection.value = current;
}

function onKeydown(event) {
  if (event.key === 'Escape') closeMenu();
}

function onDocumentClick(event) {
  if (!menuOpen.value) return;
  if (headerEl.value && !headerEl.value.contains(event.target)) closeMenu();
}

watch(menuOpen, (open) => {
  document.body.style.overflow = open ? 'hidden' : '';
});

onMounted(() => {
  update();
  window.addEventListener('scroll', update, { passive: true });
  window.addEventListener('resize', update, { passive: true });
  window.addEventListener('keydown', onKeydown);
  document.addEventListener('click', onDocumentClick);
});

onBeforeUnmount(() => {
  window.removeEventListener('scroll', update);
  window.removeEventListener('resize', update);
  window.removeEventListener('keydown', onKeydown);
  document.removeEventListener('click', onDocumentClick);
  document.body.style.overflow = '';
});

watch(
  () => route.fullPath,
  async () => {
    closeMenu();
    await nextTick();
    update();
  }
);
</script>

<template>
  <header ref="headerEl" class="site-header" :class="{ 'is-stuck': scrolled, 'on-dark': onDark }" id="top">
    <div class="wrap">
      <div class="header-inner">
        <RouterLink class="brand" to="/" aria-label="ProperOS 首页" @click="closeMenu">
          <BrandMark :size="32" />
          <span class="brand-text">ProperOS</span>
          <span class="brand-ver" :title="'系统版本 ' + info.version + ' · 发布标识 ' + info.release">
            {{ info.release }}
          </span>
        </RouterLink>

        <nav id="nav" class="nav" :class="{ 'is-open': menuOpen }" aria-label="主导航">
          <template v-for="item in nav" :key="item.label">
            <RouterLink
              v-if="item.section"
              :to="item.to"
              :class="{ 'is-active': route.path === '/' && activeSection === item.section }"
              @click="closeMenu"
            >
              {{ item.label }}
            </RouterLink>
            <RouterLink
              v-else
              :to="item.to"
              :class="{ 'is-active': route.path === (item.to.path || '/') }"
              @click="closeMenu"
            >
              {{ item.label }}
            </RouterLink>
          </template>
        </nav>

        <div class="header-cta">
          <RouterLink class="btn btn-sm btn-primary" :to="{ path: '/', hash: '#download' }">
            获取系统
          </RouterLink>
          <button
            type="button"
            class="menu-toggle"
            :aria-expanded="menuOpen"
            :aria-label="menuOpen ? '关闭菜单' : '打开菜单'"
            aria-controls="nav"
            @click="menuOpen = !menuOpen"
          >
            <span></span><span></span><span></span>
          </button>
        </div>
      </div>
    </div>
  </header>
</template>
