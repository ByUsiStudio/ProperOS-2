import { createRouter, createWebHistory } from 'vue-router';
import HomeView from './views/HomeView.vue';
import AccountView from './views/AccountView.vue';

const HEADER_OFFSET = 88;

/**
 * 跨路由跳转到锚点时，目标区块可能还在页面过渡中尚未挂载，
 * 这里逐帧等待元素出现后再滚动，避免落到页面顶部。
 */
function scrollToHash(hash, behavior) {
  return new Promise((resolve) => {
    let tries = 0;
    const step = () => {
      const el = document.querySelector(hash);
      if (el) {
        const top = el.getBoundingClientRect().top + window.scrollY - HEADER_OFFSET;
        window.scrollTo({ top, behavior });
        resolve();
        return;
      }
      tries += 1;
      if (tries > 30) {
        resolve();
        return;
      }
      requestAnimationFrame(step);
    };
    step();
  });
}

const router = createRouter({
  history: createWebHistory(),
  routes: [
    { path: '/', name: 'home', component: HomeView },
    { path: '/account', name: 'account', component: AccountView },
    { path: '/account.html', redirect: '/account' },
    { path: '/index.html', redirect: '/' },
    { path: '/:pathMatch(.*)*', redirect: '/' },
  ],
  scrollBehavior(to, from, saved) {
    if (saved) return saved;
    if (to.hash) {
      const behavior = window.matchMedia('(prefers-reduced-motion: reduce)').matches
        ? 'auto'
        : 'smooth';
      return scrollToHash(to.hash, behavior);
    }
    return { top: 0 };
  },
});

router.afterEach((to) => {
  document.title =
    to.name === 'account'
      ? 'ProperOS 账户 · 登录与注册'
      : 'ProperOS 25.0.0v3 — 面向 ARM64 移动设备的 Linux 发行版';
});

export default router;
