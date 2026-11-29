# 应用商店公钥

`/etc/properos/keys/store.pub` 由构建时安装（`STORE_PUB=<path>` 或
`$WORK/keys/store.pub`）。系统只允许安装由对应私钥签名的 `.ppkg` / `.papp`：

- `.ppkg`：包内 `SIGNATURE` 是对 `FILES` 清单的 SHA-256 签名（`openssl dgst -sha256 -sign`）。
- `.papp`：旁文件 `<包名>.papp.sig` 是对整包文件的 SHA-256 签名。

开发/测试可用 `PROPEROS_DEV_ALLOW_UNSIGNED=1` 临时放行未签名包。
