/* ProperOS 官网账户入口
 * 对接 yunserverapi.properos.cn（该服务再对接 docs.cdifit.com 账户 API）。
 * 纯静态，无构建步骤；API 地址可用 ?api=https://... 或 localStorage 覆盖。
 */
(function () {
  "use strict";

  const params = new URLSearchParams(location.search);
  const API = (params.get("api") ||
    localStorage.getItem("properos.api") ||
    window.PROPEROS_API_BASE ||
    "https://yunserverapi.properos.cn").replace(/\/+$/, "");

  const $ = (id) => document.getElementById(id);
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
      const err = (data && (data.error || data.message)) || ("HTTP " + res.status);
      throw new Error(err);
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
    msg("");
  }

  async function submit(ev) {
    ev.preventDefault();
    const username = $("username").value.trim();
    const password = $("password").value;
    if (!/^[a-z][a-z0-9_.-]{2,31}$/.test(username)) {
      msg("用户名需小写字母开头，3-32 位，仅 a-z 0-9 _ . -");
      return;
    }
    if (password.length < 8) { msg("密码至少 8 位"); return; }

    $("submitBtn").disabled = true;
    msg(state.mode === "login" ? "正在登录…" : "正在注册…", true);
    try {
      if (state.mode === "register") {
        await api("/api/v1/register", {
          method: "POST",
          body: JSON.stringify({ username, password }),
        });
      }
      const data = await api("/api/v1/login", {
        method: "POST",
        body: JSON.stringify({ username, password }),
      });
      state.token = data.token || "";
      state.user = data.username || username;
      localStorage.setItem("properos.token", state.token);
      localStorage.setItem("properos.user", state.user);
      $("password").value = "";
      showLoggedIn();
    } catch (e) {
      msg("操作失败：" + e.message);
    } finally {
      $("submitBtn").disabled = false;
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

  $("tabLogin").addEventListener("click", () => setMode("login"));
  $("tabRegister").addEventListener("click", () => setMode("register"));
  $("authForm").addEventListener("submit", submit);
  $("getKey").addEventListener("click", getKey);
  $("logout").addEventListener("click", logout);

  setMode(state.token ? "login" : "login");
  if (state.token) showLoggedIn();
})();
