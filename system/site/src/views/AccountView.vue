<script setup>
import { computed, onMounted, ref } from 'vue';
import AppIcon from '../components/AppIcon.vue';

/*
 * ProperOS 账户入口
 * 对接 yunserverapi.520world.top，该服务再对接 www.cdifit.cn（Cloudreve v4）账户 API。
 * API 地址固定为线上服务，不从 URL 参数或 localStorage 读取。
 */
const params = new URLSearchParams(location.search);
const API = (
  window.PROPEROS_API_BASE ||
  'https://yunserverapi.520world.top'
).replace(/\/+$/, '');

/** 只接受站内绝对路径，拒绝 `//host`、`/\\host` 等协议相对写法。 */
function safeRedirect(raw) {
  if (typeof raw !== 'string' || !raw.startsWith('/')) return '';
  if (raw.startsWith('//') || raw.startsWith('/\\')) return '';
  return raw;
}
const afterLogin = safeRedirect(params.get('redirect'));

const mode = ref('login');
const token = ref(localStorage.getItem('properos.token') || '');
const user = ref(localStorage.getItem('properos.user') || '');
const config = ref({ cdifit: false, register_url: 'https://www.cdifit.cn' });

const username = ref('');
const password = ref('');
const captchaInput = ref('');
const captchaTicket = ref('');
const captchaImage = ref('');
const captchaVisible = ref(false);

const message = ref('');
const messageOk = ref(false);
const busy = ref(false);
const cdifitBusy = ref(false);

const deviceId = ref('');
const keyText = ref('');
const keyVisible = ref(false);
const keyBusy = ref(false);

const loggedIn = computed(() => Boolean(token.value));
const accountLabel = computed(() => (config.value.cdifit ? '邮箱' : '用户名'));
const accountPlaceholder = computed(() => (config.value.cdifit ? 'name@example.com' : '用户名'));
const submitLabel = computed(() => (mode.value === 'login' ? '登录' : '注册并登录'));
const passwordAutocomplete = computed(() =>
  mode.value === 'login' ? 'current-password' : 'new-password'
);

function setMessage(text, ok = false) {
  message.value = text || '';
  messageOk.value = ok;
}

async function api(path, options) {
  const res = await fetch(API + path, {
    headers: { 'Content-Type': 'application/json' },
    ...(options || {}),
  });
  let data = null;
  try {
    data = await res.json();
  } catch {
    /* 非 JSON 响应 */
  }
  if (!res.ok) {
    const error = new Error((data && (data.message || data.error)) || 'HTTP ' + res.status);
    error.status = res.status;
    error.data = data;
    throw error;
  }
  return data || {};
}

function resetCaptcha() {
  captchaTicket.value = '';
  captchaInput.value = '';
  captchaVisible.value = false;
}

function setMode(next) {
  mode.value = next;
  resetCaptcha();
  setMessage('');
}

async function loadCaptcha() {
  try {
    const data = await api('/api/v1/cdifit/captcha');
    captchaTicket.value = data.ticket || '';
    captchaImage.value = data.image || '';
    captchaInput.value = '';
    captchaVisible.value = true;
  } catch (error) {
    setMessage('获取验证码失败：' + error.message);
  }
}

async function loadConfig() {
  try {
    Object.assign(config.value, await api('/api/v1/config'));
  } catch {
    /* 配置接口不可用时保持默认值 */
  }
}

async function submit() {
  const account = username.value.trim();
  if (!account) {
    setMessage(config.value.cdifit ? '请输入邮箱地址' : '请输入用户名');
    return;
  }
  if (!password.value) {
    setMessage('请输入密码');
    return;
  }

  busy.value = true;
  setMessage(mode.value === 'login' ? '正在登录…' : '正在注册…', true);

  try {
    if (mode.value === 'register') {
      const body = config.value.cdifit
        ? {
            email: account,
            password: password.value,
            captcha: captchaInput.value.trim(),
            ticket: captchaTicket.value,
          }
        : { username: account, password: password.value };
      await api('/api/v1/register', { method: 'POST', body: JSON.stringify(body) });
      if (config.value.cdifit) {
        resetCaptcha();
        setMode('login');
        setMessage('注册成功，正在登录…', true);
      }
    }

    const payload = config.value.cdifit
      ? {
          email: account,
          password: password.value,
          captcha: captchaInput.value.trim(),
          ticket: captchaTicket.value,
        }
      : { username: account, password: password.value };

    const data = await api('/api/v1/login', { method: 'POST', body: JSON.stringify(payload) });
    token.value = data.token || '';
    user.value = data.username || account;
    localStorage.setItem('properos.token', token.value);
    localStorage.setItem('properos.user', user.value);
    password.value = '';
    resetCaptcha();
    setMessage('');
    if (afterLogin) {
      location.href = afterLogin;
      return;
    }
  } catch (error) {
    if (error.data && error.data.error === 'captcha_required') {
      await loadCaptcha();
      setMessage('请输入图形验证码后重试');
    } else if (error.status === 428) {
      setMessage('该 Cdifit 账户启用了两步验证，请先在 Cdifit 完成 2FA 或使用 Cdifit 登录');
    } else {
      setMessage('操作失败：' + error.message);
    }
  } finally {
    busy.value = false;
  }
}

async function cdifitLogin() {
  cdifitBusy.value = true;
  try {
    const data = await api(
      '/api/v1/cdifit/oauth/start?redirect=' + encodeURIComponent(location.href.split('#')[0])
    );
    if (data.authorize_url) {
      location.href = data.authorize_url;
      return;
    }
    setMessage('Cdifit 未返回授权地址');
  } catch (error) {
    setMessage('Cdifit 登录不可用：' + error.message);
  } finally {
    cdifitBusy.value = false;
  }
}

function goRegister() {
  location.href = config.value.register_url || 'https://www.cdifit.cn';
}

async function getKey() {
  const device = deviceId.value.trim().toUpperCase();
  keyVisible.value = true;
  keyText.value = '';
  if (!/^[A-Z0-9]{4}(-[A-Z0-9]{4}){3}$/.test(device)) {
    keyText.value = '设备码格式应为 A1B2-C3D4-E5F6-7890';
    return;
  }
  if (!token.value) {
    keyText.value = '请先登录后再获取解锁密钥';
    return;
  }

  keyBusy.value = true;
  try {
    const data = await api('/api/v1/unlock/request', {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        Authorization: 'Bearer ' + token.value,
      },
      body: JSON.stringify({ device_id: device }),
    });
    keyText.value =
      '解锁密钥：' +
      (data.key || '(未返回)') +
      (data.expires_at ? '（有效期至 ' + data.expires_at + '）' : '');
  } catch (error) {
    keyText.value = '获取失败：' + error.message;
  } finally {
    keyBusy.value = false;
  }
}

function logout() {
  token.value = '';
  user.value = '';
  localStorage.removeItem('properos.token');
  localStorage.removeItem('properos.user');
  setMode('login');
  setMessage('已退出登录', true);
}

onMounted(() => {
  const hash = new URLSearchParams(location.hash.replace(/^#/, ''));
  if (hash.get('cdifit_token')) {
    token.value = hash.get('cdifit_token');
    user.value = hash.get('username') || 'Cdifit 用户';
    localStorage.setItem('properos.token', token.value);
    localStorage.setItem('properos.user', user.value);
    history.replaceState(null, '', location.pathname + location.search);
  }

  const oauthError = params.get('cdifit_error') || hash.get('cdifit_error');
  if (oauthError) setMessage('Cdifit 登录失败：' + oauthError);

  loadConfig();
});
</script>

<template>
  <section class="account-page">
    <div class="account-backdrop" aria-hidden="true"></div>

    <div class="wrap account-grid">
      <aside class="account-intro">
        <p class="eyebrow"><span class="eyebrow-line"></span>ProperOS Account</p>
        <h1>一个账户，<br /><em>管理设备与解锁</em></h1>
        <p class="account-lead">
          登录后可获取 ProLoader 官方解锁密钥、管理设备与已购应用。账户服务由
          <code>yunserverapi.520world.top</code> 提供。
        </p>

        <ul class="account-points">
          <li>
            <span class="point-ico"><AppIcon name="key" /></span>
            <div><b>解锁密钥</b><span>绑定设备码，一次性使用，24 小时有效</span></div>
          </li>
          <li>
            <span class="point-ico"><AppIcon name="shield" /></span>
            <div><b>商店签名</b><span>只允许安装商店签名的 .ppkg / .papp</span></div>
          </li>
          <li>
            <span class="point-ico"><AppIcon name="cpu" /></span>
            <div><b>设备绑定</b><span>在设备上运行 proloader device-id 获取设备码</span></div>
          </li>
        </ul>

        <div class="account-service">
          <span class="dot"></span>
          <span>账户服务在线 · yunserverapi.520world.top</span>
        </div>
      </aside>

      <section class="auth-card" aria-labelledby="auth-title">
        <header class="auth-head">
          <h2 id="auth-title">{{ loggedIn ? '账户控制台' : '登录 ProperOS 账户' }}</h2>
          <p>
            {{ loggedIn ? '管理解锁密钥与已绑定设备。' : '使用用户名密码，或通过 Cdifit 账户登录。' }}
          </p>
        </header>

        <template v-if="!loggedIn">
          <div class="auth-tabs" role="tablist" aria-label="登录或注册">
            <button
              type="button"
              role="tab"
              :class="{ on: mode === 'login' }"
              :aria-selected="mode === 'login'"
              @click="setMode('login')"
            >
              登录
            </button>
            <button
              type="button"
              role="tab"
              :class="{ on: mode === 'register' }"
              :aria-selected="mode === 'register'"
              @click="setMode('register')"
            >
              注册
            </button>
          </div>

          <div v-if="config.cdifit" class="cdifit-block">
            <button
              class="btn btn-primary btn-block"
              type="button"
              :disabled="cdifitBusy"
              @click="cdifitLogin"
            >
              {{ cdifitBusy ? '正在跳转…' : '使用 Cdifit 账户登录' }}
            </button>
            <button class="btn btn-ghost btn-block" type="button" @click="goRegister">
              去 Cdifit 注册账户
            </button>
            <div class="auth-or"><span>或使用邮箱与密码</span></div>
          </div>

          <form class="auth-form" @submit.prevent="submit">
            <label for="username">{{ accountLabel }}</label>
            <input
              id="username"
              v-model="username"
              name="username"
              autocomplete="username"
              :placeholder="accountPlaceholder"
              required
            />

            <label for="password">密码</label>
            <input
              id="password"
              v-model="password"
              name="password"
              type="password"
              :autocomplete="passwordAutocomplete"
              placeholder="密码"
              required
            />

            <div v-if="captchaVisible" class="captcha-row">
              <label for="captcha">图形验证码</label>
              <div class="captcha">
                <input
                  id="captcha"
                  v-model="captchaInput"
                  autocomplete="off"
                  placeholder="请输入图中字符"
                />
                <img :src="captchaImage" alt="验证码" title="点击刷新" @click="loadCaptcha" />
              </div>
            </div>

            <button class="btn btn-primary btn-block auth-submit" type="submit" :disabled="busy">
              {{ busy ? '处理中…' : submitLabel }}
            </button>
            <p class="auth-msg" :class="{ ok: messageOk }" role="status">{{ message }}</p>
          </form>
        </template>

        <template v-else>
          <div class="account-row">
            <span>当前账户</span>
            <b>{{ user || '已登录' }}</b>
          </div>

          <div class="device-block">
            <label for="deviceId">设备码</label>
            <p class="field-hint">在设备上运行 <code>proloader device-id</code> 获取</p>
            <input
              id="deviceId"
              v-model="deviceId"
              placeholder="A1B2-C3D4-E5F6-7890"
              spellcheck="false"
            />
            <button
              class="btn btn-primary btn-block"
              type="button"
              :disabled="keyBusy"
              @click="getKey"
            >
              {{ keyBusy ? '请求中…' : '获取 ProLoader 解锁密钥' }}
            </button>
            <div v-if="keyVisible" class="keybox">{{ keyText }}</div>
          </div>

          <div class="device-block upload-entry">
            <label>开发者上传</label>
            <p class="field-hint">上传 .ppkg / .papp 应用包，审核通过后进入应用目录。</p>
            <RouterLink class="btn btn-ghost btn-block" to="/upload">
              前往上传应用包
            </RouterLink>
          </div>

          <p class="auth-msg" :class="{ ok: messageOk }" role="status">{{ message }}</p>
          <button class="btn btn-ghost btn-block" type="button" @click="logout">退出登录</button>
        </template>

        <footer class="auth-foot">
          账户服务
          <a href="https://www.520world.top" target="_blank" rel="noopener">www.520world.top</a>
          · ByUsi Studio
        </footer>
      </section>
    </div>
  </section>
</template>
