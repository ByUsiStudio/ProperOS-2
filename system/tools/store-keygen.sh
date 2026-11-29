#!/usr/bin/env bash
# 生成 ProperOS 应用商店签名密钥（RSA-3072；与 openssl dgst -sha256 兼容）。
# 私钥只应保存在构建机/签名机，公钥随系统镜像安装到
# /etc/properos/keys/store.pub。
#
# 用法：bash store-keygen.sh [输出目录]     # 默认 build/keys
set -euo pipefail
OUT="${1:-build/keys}"
mkdir -p "$OUT"
chmod 0700 "$OUT"

if [ -f "$OUT/store.key" ]; then
    echo "已存在: $OUT/store.key（不覆盖）" >&2
else
    openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out "$OUT/store.key"
    chmod 0600 "$OUT/store.key"
fi
openssl pkey -in "$OUT/store.key" -pubout -out "$OUT/store.pub"
echo "私钥: $OUT/store.key"
echo "公钥: $OUT/store.pub"
echo "安装公钥: install -Dm644 $OUT/store.pub <rootfs>/etc/properos/keys/store.pub"
