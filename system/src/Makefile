# ProperOS 25.0.0 Mobile · 原生组件
# 用法：make ARCH=arm64  /  make install DESTDIR=/root/build/rootfs-arm64

ARCH ?= x86_64
ifeq ($(ARCH),arm64)
CROSS ?= aarch64-linux-gnu-
else
CROSS ?=
endif
CC      := $(CROSS)gcc
STRIP   := $(CROSS)strip
AR      := $(CROSS)ar
# 构建机本地编译器：prosign 必须在构建机执行，不能用交叉编译器
HOSTCC  ?= cc

CFLAGS  := -O2 -static -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
           -Wno-misleading-indentation -Wno-format-truncation \
           -DPROPEROS_ARCH=\"$(ARCH)\"
LDFLAGS := -static -lm

BIN := build/$(ARCH)
COMMON := common/util.c common/sha256.c
UNLOCK_RECORD := common/unlock_record.c
INCS   := -Icommon

# 引导产物验签（M3/L1）：构建期把公钥 hex 编进 ProLoader。
# 文件由 20-rootfs.sh 在 make 之前生成；缺失时只做 SHA-256 完整性校验。
BOOT_PUBKEY := $(strip $(shell cat $(BIN)/boot_pubkey.hex 2>/dev/null))
ifneq ($(BOOT_PUBKEY),)
CFLAGS += -DPROPEROS_BOOT_PUBKEY=\"$(BOOT_PUBKEY)\"
# 公钥变化必须触发重链，否则换钥后旧二进制仍认旧签名
BOOT_PUBKEY_DEP := $(BIN)/boot_pubkey.hex
endif

# libpro：ProSD 客户端库（应用唯一入口），产出 libpro.a 与安装用头文件
LIBPRO_HDR := common/libpro/libpro.h
# 协议编解码（proto.c）同时编进 libpro.a：客户端也需要 ps_wr_* / ps_req_parse，
# 否则应用链接 libpro.a 会出现未定义符号。
LIBPRO_OBJ := $(BIN)/obj/libpro.o $(BIN)/obj/proto.o
LIBPRO     := $(BIN)/libpro.a

# ProSD：系统属性/配置/权限/事件的唯一服务
PROSD_SRC := prosd/main.c prosd/proto.c prosd/sysfs.c prosd/backends.c \
             prosd/permdb.c prosd/audit.c

TARGETS := $(BIN)/proloader $(BIN)/stboot $(BIN)/properd $(BIN)/papp \
           $(BIN)/ppkg $(BIN)/properos-bootctl $(BIN)/sudo-gate \
           $(BIN)/prokmg $(BIN)/prosd

all: $(TARGETS)

$(BIN):
	mkdir -p $@

$(BIN)/proloader: proloader/proloader.c $(UNLOCK_RECORD) common/ed25519.c $(COMMON) $(BOOT_PUBKEY_DEP) | $(BIN)
	$(CC) $(CFLAGS) $(INCS) -o $@ $(filter %.c,$^) $(LDFLAGS)

$(BIN)/stboot: stboot/stboot.c $(COMMON) | $(BIN)
	$(CC) $(CFLAGS) $(INCS) -o $@ $^ $(LDFLAGS)

$(BIN)/properd: properd/properd.c $(COMMON) | $(BIN)
	$(CC) $(CFLAGS) $(INCS) -o $@ $^ $(LDFLAGS)

$(BIN)/prosd: $(PROSD_SRC) prosd/prosd.h $(COMMON) | $(BIN)
	$(CC) $(CFLAGS) $(INCS) -o $@ $(PROSD_SRC) $(COMMON) $(LDFLAGS)

# libpro 静态库：应用链接 libpro.a 即可，不直接碰 socket/sysfs
$(BIN)/obj/libpro.o: common/libpro/libpro.c $(LIBPRO_HDR) prosd/prosd.h | $(BIN)
	mkdir -p $(BIN)/obj
	$(CC) $(CFLAGS) $(INCS) -pthread -c -o $@ common/libpro/libpro.c

$(BIN)/obj/proto.o: prosd/proto.c prosd/prosd.h | $(BIN)
	mkdir -p $(BIN)/obj
	$(CC) $(CFLAGS) $(INCS) -c -o $@ prosd/proto.c

$(BIN)/libpro.a: $(LIBPRO_OBJ)
	$(AR) rcs $@ $^

$(BIN)/papp: papp/papp.c $(LIBPRO) $(COMMON) | $(BIN)
	$(CC) $(CFLAGS) $(INCS) -o $@ papp/papp.c $(LIBPRO) $(COMMON) $(LDFLAGS) -pthread

$(BIN)/ppkg: ppkg/ppkg.c $(COMMON) | $(BIN)
	$(CC) $(CFLAGS) $(INCS) -o $@ $^ $(LDFLAGS)

$(BIN)/properos-bootctl: bootctl/bootctl.c common/ed25519.c $(COMMON) | $(BIN)
	$(CC) $(CFLAGS) $(INCS) -o $@ $^ $(LDFLAGS)

$(BIN)/sudo-gate: sudo-gate/sudo_gate.c | $(BIN)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

# 构建机工具：prosign 负责生成引导签名密钥并签 SHA256SUMS。
# 20-rootfs.sh 必须在 make 之前先生成公钥头文件，所以单独暴露目标。
HOSTBIN := build/host

$(HOSTBIN):
	mkdir -p $@

$(HOSTBIN)/prosign: tools/prosign.c common/ed25519.c common/ed25519.h | $(HOSTBIN)
	$(HOSTCC) -O2 -std=gnu11 -Wall -Wextra -o $@ tools/prosign.c common/ed25519.c

host-tools: $(HOSTBIN)/prosign

# ---- prokmg（ProKmg 进程管理器，Rust）----
# 目录 prokmg/ 是独立 crate，靠 cargo 构建（构建机需要 Rust 工具链）。
# arm64 用 aarch64-unknown-linux-gnu + crt-static（见 prokmg/.cargo/config.toml），
# 产物是静态单文件，不绑目标机 glibc 版本，也就不必再引入一套 musl 交叉工具链。
CARGO ?= cargo
PROKMG_SRC := prokmg
ifeq ($(ARCH),arm64)
PROKMG_TARGET := aarch64-unknown-linux-gnu
else
PROKMG_TARGET := x86_64-unknown-linux-gnu
endif
PROKMG_TARGET_DIR := $(abspath $(BIN))/cargo

$(BIN)/prokmg: $(wildcard $(PROKMG_SRC)/src/*.rs) $(PROKMG_SRC)/Cargo.toml $(PROKMG_SRC)/Cargo.lock | $(BIN)
	cd $(PROKMG_SRC) && CARGO_TARGET_DIR=$(PROKMG_TARGET_DIR) \
	    $(CARGO) build --release --locked --target $(PROKMG_TARGET)
	cp $(PROKMG_TARGET_DIR)/$(PROKMG_TARGET)/release/prokmg $@

install: all
	install -d $(DESTDIR)/var/cache/properos/ppkg $(DESTDIR)/var/log/properos
	install -Dm755 $(BIN)/proloader          $(DESTDIR)/usr/lib/properos/proloader
	install -Dm755 $(BIN)/stboot             $(DESTDIR)/usr/lib/properos/stboot
	install -Dm755 $(BIN)/properd            $(DESTDIR)/usr/sbin/properd
	install -Dm755 $(BIN)/prosd              $(DESTDIR)/usr/sbin/prosd
	install -Dm644 $(BIN)/libpro.a           $(DESTDIR)/usr/lib/libpro.a
	install -Dm644 $(LIBPRO_HDR)             $(DESTDIR)/usr/include/libpro.h
	install -Dm755 $(BIN)/papp               $(DESTDIR)/usr/bin/papp
	install -Dm755 $(BIN)/ppkg               $(DESTDIR)/usr/bin/ppkg
	install -Dm755 $(BIN)/properos-bootctl   $(DESTDIR)/usr/sbin/properos-bootctl
	install -Dm755 $(BIN)/sudo-gate         $(DESTDIR)/usr/lib/properos/sudo-gate
	install -Dm755 $(BIN)/prokmg             $(DESTDIR)/usr/bin/prokmg
	install -Dm755 ../tools/mok-enroll.sh    $(DESTDIR)/usr/sbin/properos-mok-enroll
	install -Dm755 ppkg/deb2ppkg.sh          $(DESTDIR)/usr/lib/properos/deb2ppkg
	install -Dm755 ppkg/dpkg-shim.sh         $(DESTDIR)/usr/lib/properos/dpkg-shim

# 解析器/哈希回归测试（需要宿主机 gcc；ASan 默认开启，SAN=0 关闭）
test:
	bash tests/run-tests.sh

clean:
	rm -rf build tests/build

.PHONY: all install clean test host-tools
