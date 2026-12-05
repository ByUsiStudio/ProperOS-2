<script setup>
import { computed, ref } from 'vue';
import SectionHead from './SectionHead.vue';
import PhoneFrame from './PhoneFrame.vue';
import RichText from './RichText.vue';
import { installerNotes, installerSteps } from '../data/content';

const activeId = ref(installerSteps[0].id);
const active = computed(() => installerSteps.find((step) => step.id === activeId.value));
</script>

<template>
  <section class="section" id="installer">
    <div class="wrap">
      <SectionHead
        eyebrow="安装器"
        title="四步装完，触摸也能操作"
        sub="从 ISO 启动直接进入图形向导，渲染到 framebuffer，不依赖 X11、Wayland 或 GPU 用户态；没有 framebuffer 时自动回退文本向导。"
      />

      <div class="installer">
        <div class="inst-steps" role="tablist" aria-label="安装步骤">
          <button
            v-for="step in installerSteps"
            :key="step.id"
            type="button"
            role="tab"
            class="inst-step"
            :class="{ 'is-active': activeId === step.id }"
            :aria-selected="activeId === step.id"
            @click="activeId = step.id"
          >
            <span class="step-n">{{ step.n }}</span>
            <span class="step-body">
              <b>{{ step.title }}</b>
              <small>{{ step.desc }}</small>
            </span>
          </button>
        </div>

        <figure class="inst-shot">
          <div class="inst-counter mono">
            {{ active.n.padStart(2, '0') }} / {{ String(installerSteps.length).padStart(2, '0') }}
          </div>
          <PhoneFrame small>
            <Transition name="shot" mode="out-in">
              <img
                :key="active.id"
                :src="active.image"
                :alt="active.alt"
                width="720"
                height="1280"
                loading="lazy"
              />
            </Transition>
          </PhoneFrame>
          <figcaption>{{ active.caption }}</figcaption>
          <div class="inst-dots" aria-hidden="true">
            <span
              v-for="step in installerSteps"
              :key="step.id"
              :class="{ on: step.id === activeId }"
            ></span>
          </div>
        </figure>
      </div>

      <div class="note-row">
        <div v-for="note in installerNotes" :key="note.title" class="note">
          <b>{{ note.title }}</b>
          <code v-if="note.code">{{ note.code }}</code>
          <RichText v-else tag="span" :text="note.text" />
        </div>
      </div>
    </div>
  </section>
</template>
