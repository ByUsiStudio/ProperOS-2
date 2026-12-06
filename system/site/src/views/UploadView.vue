<script setup>
import { computed, onMounted, ref, shallowRef, watch } from 'vue';
import AppIcon from '../components/AppIcon.vue';

/*
 * ProperOS 应用包上传
 * 直接对接 Yun 后端的 /api/v1/store/packages/upload。
 * 账户 token 与 AccountView 共用 localStorage 的 properos.token / properos.user。
 */
const params = new URLSearchParams(location.search);
const API = (
  params.get('api') ||
  localStorage.getItem('properos.api') ||
  window.PROPEROS_API_BASE ||
  'https://yunserverapi.520world.top'
).replace(/\/+$/, '');

const ID_RE = /^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$/;
const VERSION_RE = /^[A-Za-z0-9][A-Za-z0-9._+-]{0,31}$/;
const DEFAULT_MAX_BYTES = 128 * 1024 * 1024;

const token = ref(localStorage.getItem('properos.token') || '');
const username = ref(localStorage.getItem('properos.user') || '');
const loggedIn = computed(() => Boolean(token.value));

const config = ref({
  upload: {
    max_bytes: DEFAULT_MAX_BYTES,
    extensions: ['.ppkg', '.papp'],
    max_pending: 20,
    review_required: true,
  },
});

const form = ref({
  id: '',
  version: '',
  name: '',
  summary: '',
  author: '',
  categories: '',
  description: '',
});
const selectedFile = shallowRef(null);
const fileInput = ref(null);
const dragOver = ref(false);
const busy = ref(false);
const progress = ref(0);
const result = ref(null);
const message = ref('');
const messageOk = ref(false);

const filters = [
  { key: 'all', label: '全部' },
  { key: 'pending', label: '待审核' },
  { key: 'approved', label: '已通过' },
  { key: 'rejected', label: '已拒绝' },
];
const uploadsStatus = ref('all');
const uploads = ref([]);
const uploadsTotal = ref(0);
const uploadsBusy = ref(false);
const historyError = ref('');

const maxBytes = computed(
  () => Number(config.value.upload.max_bytes) || DEFAULT_MAX_BYTES
);
const maxMb = computed(() => Math.max(1, Math.round(maxBytes.value / 1024 / 1024)));
const allowedExtensions = computed(
  () => config.value.upload.extensions || ['.ppkg', '.papp']
);
const accept = computed(() => allowedExtensions.value.join(','));

function setMessage(text, ok = false) {
  message.value = text || '';
  messageOk.value = ok;
}

function clearSession() {
  token.value = '';
  username.value = '';
  localStorage.removeItem('properos.token');
  localStorage.removeItem('properos.user');
}

async function api(path, options = {}) {
  const headers = {
    'Content-Type': 'application/json',
    ...(options.headers || {}),
  };
  const res = await fetch(API + path, { ...options, headers });
  let data = null;
  try {
    data = await res.json();
  } catch {
    /* 非 JSON 响应 */
  }
  if (!res.ok) {
    const error = new Error(
      (data && (data.message || data.error)) || 'HTTP ' + res.status
    );
    error.status = res.status;
    error.data = data;
    throw error;
  }
  return data || {};
}

async function loadConfig() {
  try {
    const data = await api('/api/v1/config');
    if (!data || typeof data !== 'object') return;
    config.value = {
      ...config.value,
      ...data,
      upload: { ...config.value.upload, ...(data.upload || {}) },
    };
  } catch {
    /* 配置接口不可用时保持默认上限 */
  }
}

function formatSize(bytes) {
  const value = Number(bytes) || 0;
  if (value < 1024) return value + ' B';
  if (value < 1024 * 1024) return (value / 1024).toFixed(1) + ' KB';
  return (value / 1024 / 1024).toFixed(1) + ' MB';
}

function formatTime(value) {
  return typeof value === 'string' && value
    ? value.replace('T', ' ').replace('Z', ' UTC')
    : '—';
}

function statusLabel(status) {
  return (
    { pending: '待审核', approved: '已通过', rejected: '已拒绝' }[status] ||
    status ||
    '未知'
  );
}

function downloadUrl(item) {
  return (
    API +
    '/api/v1/store/packages/' +
    encodeURIComponent(item.package_id) +
    '/' +
    encodeURIComponent(item.version) +
    '/download'
  );
}

function clearFile() {
  selectedFile.value = null;
  if (fileInput.value) fileInput.value.value = '';
}

function setFile(file) {
  clearFile();
  if (!file) return;
  const name = String(file.name || '');
  const dot = name.lastIndexOf('.');
  const extension = dot >= 0 ? name.slice(dot).toLowerCase() : '';
  if (!allowedExtensions.value.includes(extension)) {
    setMessage('只接受 ' + allowedExtensions.value.join(' / ') + ' 文件。');
    return;
  }
  if (file.size <= 0) {
    setMessage('文件内容为空，请重新选择。');
    return;
  }
  if (file.size > maxBytes.value) {
    setMessage('文件超过 ' + maxMb.value + ' MB 上限。');
    return;
  }

  selectedFile.value = file;
  const stem = name.slice(0, dot);
  const match = stem.match(/^(.+?)[-_]v?(\d+(?:\.\d+)*)$/);
  if (match) {
    if (!form.value.id) form.value.id = match[1];
    if (!form.value.version) form.value.version = match[2];
  }
  if (!form.value.name) form.value.name = match ? match[1] : stem;
  setMessage('');
}

function onFileChange(event) {
  setFile(event.target.files && event.target.files[0]);
}

function onDrop(event) {
  dragOver.value = false;
  setFile(event.dataTransfer && event.dataTransfer.files && event.dataTransfer.files[0]);
}

function categoryList() {
  return [
    ...new Set(
      form.value.categories
        .split(/[,，]/)
        .map((item) => item.trim())
        .filter(Boolean)
    ),
  ].slice(0, 10);
}

function validateForm() {
  if (!loggedIn.value) return '请先登录后再上传。';
  if (!selectedFile.value) return '请选择 .ppkg / .papp 文件。';
  if (!ID_RE.test(form.value.id.trim())) {
    return '包 ID 需以字母或数字开头，只能包含字母、数字、点、下划线和短横线。';
  }
  if (!VERSION_RE.test(form.value.version.trim())) {
    return '版本号需以字母或数字开头，只能包含字母、数字、点、加号和短横线。';
  }
  if (!form.value.name.trim()) return '请填写显示名称。';
  return '';
}

async function submitUpload() {
  const error = validateForm();
  if (error) {
    setMessage(error);
    return;
  }

  const file = selectedFile.value;
  const query = new URLSearchParams({
    id: form.value.id.trim(),
    version: form.value.version.trim(),
    filename: file.name,
    name: form.value.name.trim(),
    summary: form.value.summary.trim(),
    description: form.value.description.trim(),
    author: form.value.author.trim(),
    categories: categoryList().join(','),
  });

  busy.value = true;
  progress.value = 0;
  result.value = null;
  setMessage('正在上传…', true);

  const xhr = new XMLHttpRequest();
  xhr.open('POST', API + '/api/v1/store/packages/upload?' + query.toString(), true);
  xhr.setRequestHeader('Authorization', 'Bearer ' + token.value);
  xhr.setRequestHeader('Content-Type', 'application/octet-stream');
  xhr.upload.onprogress = (event) => {
    if (event.lengthComputable) {
      progress.value = Math.round((event.loaded / event.total) * 100);
    }
  };
  xhr.onload = () => {
    busy.value = false;
    let data = null;
    try {
      data = JSON.parse(xhr.responseText);
    } catch {
      /* 非 JSON 响应 */
    }
    if (xhr.status === 201 && data) {
      progress.value = 100;
      result.value = data;
      setMessage('上传成功，等待管理员审核。', true);
      clearFile();
      loadUploads();
      return;
    }
    if (xhr.status === 401) {
      clearSession();
      setMessage('登录已过期，请重新登录后再上传。');
      return;
    }
    setMessage(
      '上传失败：' +
        ((data && (data.message || data.error)) || 'HTTP ' + xhr.status)
    );
  };
  xhr.onerror = () => {
    busy.value = false;
    setMessage('网络错误，上传失败，请稍后重试。');
  };
  xhr.send(file);
}

async function loadUploads() {
  if (!loggedIn.value) {
    uploads.value = [];
    uploadsTotal.value = 0;
    return;
  }
  uploadsBusy.value = true;
  historyError.value = '';
  try {
    const suffix =
      uploadsStatus.value === 'all'
        ? ''
        : '&status=' + encodeURIComponent(uploadsStatus.value);
    const data = await api('/api/v1/store/packages/uploads?limit=50' + suffix, {
      headers: { Authorization: 'Bearer ' + token.value },
    });
    uploads.value = Array.isArray(data.items) ? data.items : [];
    uploadsTotal.value = Number(data.total) || 0;
  } catch (error) {
    if (error.status === 401) {
      clearSession();
      historyError.value = '登录已过期，请重新登录。';
    } else {
      historyError.value = '加载上传记录失败：' + error.message;
    }
  } finally {
    uploadsBusy.value = false;
  }
}

watch(uploadsStatus, loadUploads);

onMounted(async () => {
  await loadConfig();
  if (loggedIn.value) loadUploads();
});
</script>

<template>
  <section class="upload-page">
    <div class="account-backdrop" aria-hidden="true"></div>

    <div class="wrap upload-grid">
      <aside class="account-intro upload-intro">
        <p class="eyebrow"><span class="eyebrow-line"></span>Package Upload</p>
        <h1>把你的应用，<br /><em>带进 ProperOS</em></h1>
        <p class="account-lead">
          上传 <code>.ppkg</code> 或 <code>.papp</code> 应用包，管理员审核通过后会自动出现在
          ProperOS 应用目录中。包文件先进入待审核区，不会直接公开。
        </p>

        <ul class="account-points">
          <li>
            <span class="point-ico"><AppIcon name="upload" /></span>
            <div>
              <b>只收 ppkg / papp</b>
              <span>单文件最大 {{ maxMb }} MB，需登录 ProperOS 账户</span>
            </div>
          </li>
          <li>
            <span class="point-ico"><AppIcon name="shield" /></span>
            <div>
              <b>人工审核后发布</b>
              <span>审核通过才写入 packages/ 并生成元数据</span>
            </div>
          </li>
          <li>
            <span class="point-ico"><AppIcon name="file" /></span>
            <div>
              <b>元数据自动整理</b>
              <span>包 ID、版本、名称、分类与 SHA-256 一并登记</span>
            </div>
          </li>
        </ul>

        <div class="account-service">
          <span class="dot"></span>
          <span>上传服务 · yunserverapi.520world.top</span>
        </div>
      </aside>

      <section class="auth-card upload-card" aria-labelledby="upload-title">
        <header class="auth-head">
          <h2 id="upload-title">上传应用包</h2>
          <p>支持 .ppkg 与 .papp；提交后进入待审核队列。</p>
        </header>

        <template v-if="!loggedIn">
          <div class="upload-login">
            <p>上传需要先登录 ProperOS 账户。</p>
            <RouterLink
              class="btn btn-primary btn-block"
              :to="{ path: '/account', query: { redirect: '/upload' } }"
            >
              前往登录 / 注册
            </RouterLink>
          </div>
        </template>

        <template v-else>
          <div class="account-row">
            <span>当前账户</span>
            <b>{{ username || '已登录' }}</b>
          </div>

          <form class="auth-form upload-form" @submit.prevent="submitUpload">
            <div class="form-row">
              <div>
                <label for="pkg-id">包 ID</label>
                <input
                  id="pkg-id"
                  v-model="form.id"
                  placeholder="例如 miao.byusistudio.hello"
                  spellcheck="false"
                  maxlength="64"
                  required
                />
              </div>
              <div>
                <label for="pkg-version">版本</label>
                <input
                  id="pkg-version"
                  v-model="form.version"
                  placeholder="例如 25.0.0"
                  spellcheck="false"
                  maxlength="32"
                  required
                />
              </div>
            </div>

            <label for="pkg-name">显示名称</label>
            <input
              id="pkg-name"
              v-model="form.name"
              placeholder="例如 示例应用"
              maxlength="128"
              required
            />

            <div class="form-row">
              <div>
                <label for="pkg-author">作者</label>
                <input
                  id="pkg-author"
                  v-model="form.author"
                  placeholder="例如 ByUsi Studio"
                  maxlength="128"
                />
              </div>
              <div>
                <label for="pkg-categories">分类（逗号分隔）</label>
                <input
                  id="pkg-categories"
                  v-model="form.categories"
                  placeholder="例如 utility,tools"
                  maxlength="200"
                />
              </div>
            </div>

            <label for="pkg-summary">一句话简介</label>
            <input
              id="pkg-summary"
              v-model="form.summary"
              placeholder="显示在应用目录中的简短说明"
              maxlength="256"
            />

            <label for="pkg-description">详细说明（可选）</label>
            <textarea
              id="pkg-description"
              v-model="form.description"
              rows="4"
              maxlength="4000"
              placeholder="应用功能、依赖、权限或更新内容"
            ></textarea>

            <label>应用包文件</label>
            <label
              class="file-drop"
              :class="{ 'is-over': dragOver }"
              @dragover.prevent="dragOver = true"
              @dragleave.prevent="dragOver = false"
              @drop.prevent="onDrop"
            >
              <input
                ref="fileInput"
                type="file"
                :accept="accept"
                @change="onFileChange"
              />
              <span class="file-drop-title">
                {{ selectedFile ? selectedFile.name : '点击选择或拖入 .ppkg / .papp' }}
              </span>
              <span class="file-drop-hint">
                {{ selectedFile ? formatSize(selectedFile.size) : '最大 ' + maxMb + ' MB' }}
              </span>
            </label>

            <div v-if="busy" class="upload-progress" aria-hidden="true">
              <span :style="{ width: progress + '%' }"></span>
            </div>

            <button
              class="btn btn-primary btn-block auth-submit"
              type="submit"
              :disabled="busy"
            >
              {{ busy ? '上传中 ' + progress + '%' : '提交审核' }}
            </button>
            <p class="auth-msg" :class="{ ok: messageOk }" role="status">
              {{ message }}
            </p>
          </form>

          <div v-if="result" class="upload-result">
            <b>已进入待审核队列</b>
            <p>上传 ID：{{ result.upload_id }} · 大小：{{ formatSize(result.size) }}</p>
            <p class="mono">SHA-256：{{ result.sha256 }}</p>
          </div>
        </template>

        <footer class="auth-foot">
          审核通过后自动生成 <code>.json</code> 元数据并出现在
          <code>/api/v1/store/packages</code>
        </footer>
      </section>
    </div>

    <section class="wrap upload-history" aria-labelledby="uploads-title">
      <div class="upload-history-head">
        <div>
          <h2 id="uploads-title">我的上传</h2>
          <p>查看审核状态与审核备注；共 {{ uploadsTotal }} 条。</p>
        </div>
        <button
          v-if="loggedIn"
          class="btn btn-ghost btn-sm"
          type="button"
          :disabled="uploadsBusy"
          @click="loadUploads"
        >
          {{ uploadsBusy ? '刷新中…' : '刷新' }}
        </button>
      </div>

      <div v-if="!loggedIn" class="upload-empty">
        登录后可查看自己的上传记录。
        <RouterLink :to="{ path: '/account', query: { redirect: '/upload' } }">
          去登录
        </RouterLink>
      </div>

      <template v-else>
        <div class="upload-filters" role="tablist" aria-label="上传状态筛选">
          <button
            v-for="filter in filters"
            :key="filter.key"
            type="button"
            role="tab"
            :aria-selected="uploadsStatus === filter.key"
            :class="{ on: uploadsStatus === filter.key }"
            @click="uploadsStatus = filter.key"
          >
            {{ filter.label }}
          </button>
        </div>

        <p v-if="historyError" class="history-error" role="status">{{ historyError }}</p>
        <div v-if="uploadsBusy" class="upload-empty">正在加载上传记录…</div>
        <div v-else-if="!uploads.length" class="upload-empty">
          当前筛选下还没有上传记录。
        </div>
        <div v-else class="upload-list">
          <article v-for="item in uploads" :key="item.id" class="upload-item">
            <div class="upload-item-main">
              <div class="upload-item-title">
                <b>{{ item.package_id }}</b>
                <code>{{ item.version }}</code>
                <span class="status-pill" :class="'status-' + item.status">
                  {{ statusLabel(item.status) }}
                </span>
              </div>
              <p>
                {{ item.name || item.package_id }} · {{ formatSize(item.size) }} ·
                {{ formatTime(item.created_at) }}
              </p>
              <p v-if="item.review_note" class="upload-note">
                审核备注：{{ item.review_note }}
              </p>
            </div>
            <div class="upload-item-actions">
              <a
                v-if="item.status === 'approved'"
                class="btn btn-ghost btn-sm"
                :href="downloadUrl(item)"
              >
                下载
              </a>
              <span v-else class="mono upload-sha">
                {{ (item.sha256 || '').slice(0, 12) }}…
              </span>
            </div>
          </article>
        </div>
      </template>
    </section>
  </section>
</template>
