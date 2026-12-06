<script setup>
import { computed, ref } from 'vue';
import SectionHead from './SectionHead.vue';
import RichText from './RichText.vue';
import CopyButton from './CopyButton.vue';
import { cmdGrid, startTabs } from '../data/content';

const activeId = ref(startTabs[0].id);
const active = computed(() => startTabs.find((tab) => tab.id === activeId.value));
</script>

<template>
  <section class="section section-tint" id="start">
    <div class="wrap">
      <SectionHead eyebrow="快速上手" title="四条路，任选一条" />

      <div class="tabs">
        <div class="tab-bar" role="tablist" aria-label="上手方式">
          <button
            v-for="tab in startTabs"
            :key="tab.id"
            type="button"
            role="tab"
            class="tab"
            :class="{ 'is-active': activeId === tab.id }"
            :aria-selected="activeId === tab.id"
            @click="activeId = tab.id"
          >
            {{ tab.label }}
          </button>
        </div>

        <Transition name="fade" mode="out-in">
          <div :key="active.id" class="tab-panel" role="tabpanel">
            <RichText class="panel-lead" tag="p" :text="active.lead" />
            <div class="code">
              <div class="code-head">
                <span>bash</span>
                <CopyButton :text="active.code" />
              </div>
              <pre><code>{{ active.code }}</code></pre>
            </div>
            <p class="panel-hint"><RichText :text="active.hint" /></p>
            <div v-if="activeId === 'app'" class="panel-actions">
              <RouterLink class="btn btn-primary" to="/upload">
                上传应用到 ProperOS
              </RouterLink>
            </div>
          </div>
        </Transition>
      </div>

      <div class="cmd-grid">
        <div v-for="group in cmdGrid" :key="group.title" class="cmd">
          <b>{{ group.title }}</b>
          <code v-for="command in group.cmds" :key="command">{{ command }}</code>
        </div>
      </div>
    </div>
  </section>
</template>
