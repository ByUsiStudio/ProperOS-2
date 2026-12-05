/**
 * 滚动渐显指令。
 * 内容先正常渲染，只在 IntersectionObserver 可用且未开启减弱动效时才触发过渡，
 * 任何异常都会直接显示，避免把内容锁在不可见状态。
 */
export default {
  mounted(el) {
    el.classList.add('reveal');

    const reduce = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    if (reduce || !('IntersectionObserver' in window)) {
      el.classList.add('is-in');
      return;
    }

    try {
      const parent = el.parentElement;
      const index = parent ? Array.prototype.indexOf.call(parent.children, el) : 0;
      el.style.setProperty('--reveal-delay', Math.min(index, 6) * 55 + 'ms');

      const io = new IntersectionObserver(
        (entries) => {
          for (const entry of entries) {
            if (!entry.isIntersecting) continue;
            el.classList.add('is-in');
            io.unobserve(el);
          }
        },
        { rootMargin: '0px 0px -8% 0px', threshold: 0.12 }
      );
      io.observe(el);
      el._revealObserver = io;
    } catch {
      el.classList.add('is-in');
    }
  },
  unmounted(el) {
    el._revealObserver?.disconnect();
  },
};
