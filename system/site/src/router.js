import { createRouter, createWebHistory } from 'vue-router';
import HomeView from './views/HomeView.vue';
import AccountView from './views/AccountView.vue';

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
      return { el: to.hash, top: 96, behavior: 'smooth' };
    }
    return { top: 0 };
  },
});

router.afterEach((to) => {
  document.title =
    to.name === 'account'
      ? 'ProperOS 账户 · 登录与注册'
      : 'ProperOS 25.0.0 — 面向 ARM64 移动设备的 Linux 发行版';
});

export default router;
