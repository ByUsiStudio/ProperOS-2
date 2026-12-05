<script setup>
import SectionHead from './SectionHead.vue';
import { layers, stackCompare } from '../data/content';
</script>

<template>
  <section class="section section-dark" id="stack" data-dark>
    <div class="wrap">
      <SectionHead
        light
        eyebrow="架构分层"
        title="五层，全部在仓库里"
        sub="没有黑盒二进制。每一层都能从源码重建，构建脚本按顺序执行即可得到同样的镜像。"
      />

      <div class="stack">
        <div class="stack-rows">
          <div v-for="layer in layers" :key="layer.idx" v-reveal class="layer">
            <span class="layer-idx">{{ layer.idx }}</span>
            <div class="layer-copy">
              <h3>{{ layer.title }}</h3>
              <p>{{ layer.body }}</p>
            </div>
            <span class="layer-tag">{{ layer.tag }}</span>
          </div>
        </div>

        <aside v-reveal class="stack-side">
          <h3>与 ProperOS 2 的关系</h3>
          <p class="stack-note">ProperOS 2 是跑在 iApp 里的模拟环境；25.0.0 把同一套概念落到了裸机上。</p>
          <table class="mini-table">
            <thead>
              <tr><th>ProperOS 2</th><th>25.0.0</th></tr>
            </thead>
            <tbody>
              <tr v-for="row in stackCompare" :key="row.from">
                <td>{{ row.from }}</td>
                <td>{{ row.to }}</td>
              </tr>
            </tbody>
          </table>
        </aside>
      </div>
    </div>
  </section>
</template>
