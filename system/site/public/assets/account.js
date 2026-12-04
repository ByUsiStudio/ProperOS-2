/* ProperOS 官网账户入口
 * 对接 yunserverapi.520world.top；该服务再对接 www.cdifit.cn（Cloudreve v4）账户 API。
 * 纯静态，无构建步骤；API 地址可用 ?api=https://... 或 localStorage 覆盖。
 */
(function () {
  "use strict";

  const params = new URLSearchParams(location.search);
  const API = (params.get("api") ||
    localStorage.getItem("properos.api") ||
    window.PROPEROS_API_BASE ||
    "https://yunserverapi.520world.top").replace(/\/+$/, "");

  const $ = (id) => document.getElementById(id);
  const config = { cdifit: false, register_url: "https://www.cdifit.cn" };
  const state = {
    mode: "login",
    token: localStorage.getItem("properos.token") || "",
    user: localStorage.getItem("properos.user") || "",
  };

  function msg(text, ok) {
    const el = $("msg");
    el.textContent = text || "";
    el.className = "msg" + (ok ? " ok" : "");
  }

  async function api(path, opts) {
    const res = await fetch(API + path, Object.assign({
      headers: { "Content-Type": "application/json" },
    }, opts || {}));
    let data = null;
    try { data = await res.json(); } catch (_) { /* 非 JSON */ }
    if (!res.ok) {
      const err = new Error((data && (data.message || data.error)) || ("HTTP " + res.status));
      err.status = res.status;
      err.data = data;
      throw err;
    }
    return data || {};
  }

  function showLogin() {
    $("loggedIn").classList.add("hidden");
    $("authForm").classList.remove("hidden");
  }

  function showLoggedIn() {
    $("authForm").classList.add("hidden");
    $("loggedIn").classList.remove("hidden");
    $("who").textContent = state.user || "已登录";
    msg("");
  }

  function setMode(mode) {
    state.mode = mode;
    $("tabLogin").classList.toggle("on", mode === "login");
    $("tabRegister").classList.toggle("on", mode === "register");
    $("submitBtn").textContent = mode === "login" ? "登录" : "注册并登录";
    $("password").autocomplete = mode === "login" ? "current-password" : "new-password";
    resetCaptcha();
    msg("");
  }

  function applyCdifitMode() {
    if (!config.cdifit) return;
    $("userLabel").textContent = "邮箱";
    $("username").placeholder = "name@example.com";
    $("cdifitLogin").classList.remove("hidden");
    $("goRegister").classList.remove("hidden");
    $("password").autocomplete = "current-password";
  }

  let captchaTicket = "";

  async function showCaptcha() {
    try {
      const data = await api("/api/v1/cdifit/captcha");
      captchaTicket = data.ticket || "";
      $("captchaImg").src = data.image || "";
      $("captchaInput").value = "";
      $("captchaRow").classList.remove("hidden");
    } catch (e) {
      msg("获取验证码失败：" + e.message);
    }
  }

  function resetCaptcha() {
    captchaTicket = "";
    $("captchaInput").value = "";
    $("captchaRow").classList.add("hidden");
  }

  async function loadConfig() {
    try {
      Object.assign(config, await api("/api/v1/config"));
    } catch (_) {
    }
    applyCdifitMode();
  }

  async function submit(ev) {
    ev.preventDefault();
    const account = $("username").value.trim();
    const password = $("password").value;
    const captcha = $("captchaInput").value.trim();

    if (!account) { msg(config.cdifit ? "请输入邮箱地址" : "请输入用户名"); return; }
    if (!password) { msg("请输入密码"); return; }

    $("submitBtn").disabled = true;
    msg(state.mode === "login" ? "正在登录…" : "正在注册…", true);
    try {
      if (state.mode === "register") {
        const body = config.cdifit
          ? { email: account, password, captcha, ticket: captchaTicket }
          : { username: account, password };
        await api("/api/v1/register", {
          method: "POST",
          body: JSON.stringify(body),
        });
        if (config.cdifit) {
          resetCaptcha();
          setMode("login");
          msg("注册成功，正在登录…", true);
        }
      }
      const payload = config.cdifit
        ? {
            email: account,
            password,
            captcha: $("captchaInput").value.trim(),
            ticket: captchaTicket,
          }
        : { username: account, password };
      const data = await api("/api/v1/login", {
        method: "POST",
        body: JSON.stringify(payload),
      });
      state.token = data.token || "";
      state.user = data.username || account;
      localStorage.setItem("properos.token", state.token);
      localStorage.setItem("properos.user", state.user);
      $("password").value = "";
      resetCaptcha();
      showLoggedIn();
    } catch (e) {
      if (e.data && e.data.error === "captcha_required") {
        showCaptcha();
        msg("请输入图形验证码后重试");
      } else if (e.status === 428) {
        msg("该 Cdifit 账户启用了两步验证，请先在 Cdifit 完成 2FA 或使用 Cdifit 登录");
      } else {
        msg("操作失败：" + e.message);
      }
    } finally {
      $("submitBtn").disabled = false;
    }
  }

  async function cdifitLogin() {
    $("cdifitLogin").disabled = true;
    try {
      const data = await api("/api/v1/cdifit/oauth/start?redirect=" +
        encodeURIComponent(location.href.split("#")[0]));
      if (data.authorize_url) {
        location.href = data.authorize_url;
        return;
      }
      msg("Cdifit 未返回授权地址");
    } catch (e) {
      msg("Cdifit 登录不可用：" + e.message);
    } finally {
      $("cdifitLogin").disabled = false;
    }
  }

  async function getKey() {
    const device = $("deviceId").value.trim().toUpperCase();
    if (!/^[A-Z0-9]{4}(-[A-Z0-9]{4}){3}$/.test(device)) {
      $("keybox").textContent = "设备码格式应为 A1B2-C3D4-E5F6-7890";
      $("keybox").style.display = "block";
      return;
    }
    if (!state.token) { showLogin(); return; }

    $("getKey").disabled = true;
    try {
      const data = await api("/api/v1/unlock/request", {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          "Authorization": "Bearer " + state.token,
        },
        body: JSON.stringify({ device_id: device }),
      });
      $("keybox").textContent = "解锁密钥：" + (data.key || "(未返回)") +
        (data.expires_at ? "（有效期至 " + data.expires_at + "）" : "");
      $("keybox").style.display = "block";
    } catch (e) {
      $("keybox").textContent = "获取失败：" + e.message;
      $("keybox").style.display = "block";
    } finally {
      $("getKey").disabled = false;
    }
  }

  function logout() {
    state.token = "";
    state.user = "";
    localStorage.removeItem("properos.token");
    localStorage.removeItem("properos.user");
    showLogin();
    msg("已退出登录", true);
  }

  /* Cdifit OAuth 回调：yunserverapi 会带 #cdifit_token=...&username=... 回来 */
  const hash = new URLSearchParams(location.hash.replace(/^#/, ""));
  if (hash.get("cdifit_token")) {
    state.token = hash.get("cdifit_token");
    state.user = hash.get("username") || "Cdifit 用户";
    localStorage.setItem("properos.token", state.token);
    localStorage.setItem("properos.user", state.user);
    history.replaceState(null, "", location.pathname + location.search);
  }
  const oauthError = params.get("cdifit_error") || hash.get("cdifit_error");
  if (oauthError) msg("Cdifit 登录失败：" + oauthError);

  $("tabLogin").addEventListener("click", () => setMode("login"));
  $("tabRegister").addEventListener("click", () => setMode("register"));
  $("authForm").addEventListener("submit", submit);
  $("getKey").addEventListener("click", getKey);
  $("logout").addEventListener("click", logout);
  $("cdifitLogin").addEventListener("click", cdifitLogin);
  $("captchaImg").addEventListener("click", showCaptcha);
  $("goRegister").addEventListener("click", () => {
    location.href = config.register_url || "https://www.cdifit.cn";
  });

  setMode("login");
  if (state.token) showLoggedIn();
  loadConfig();
})();
