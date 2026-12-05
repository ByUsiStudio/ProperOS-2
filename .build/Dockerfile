# ProperOS 25.0.0 Mobile · ARM64 交叉构建镜像
# 目标：在 x86_64 容器内完成 arm64 内核/rootfs/镜像/ISO 全链构建
FROM debian:bookworm

ENV DEBIAN_FRONTEND=noninteractive \
    LANG=C.UTF-8 \
    ARCH=arm64

RUN apt-get update && apt-get install -y --no-install-recommends \
        # 交叉工具链（编译内核与 ProperOS C 组件）
        gcc-aarch64-linux-gnu \
        binutils-aarch64-linux-gnu \
        libc6-dev-arm64-cross \
        # 宿主编译（构建期间也可能用到 x86 工具）
        build-essential \
        # 根文件系统
        debootstrap \
        qemu-user-static \
        binfmt-support \
        # 文件系统 / 镜像 / ISO 工具
        xorriso \
        squashfs-tools \
        mtools \
        gdisk \
        dosfstools \
        e2fsprogs \
        cpio \
        gzip \
        xz-utils \
        zstd \
        # 基础工具
        make \
        gcc \
        python3 \
        python3-pip \
        file \
        rsync \
        kmod \
        libssl-dev \
        bc \
        flex \
        bison \
        libncurses-dev \
        libelf-dev \
        pkg-config \
        wget \
        curl \
        ca-certificates \
        locales \
    && rm -rf /var/lib/apt/lists/*

# qemu-aarch64-static 供 debootstrap 二阶段与 chroot 使用
RUN ln -sf /usr/bin/qemu-aarch64-static /qemu-aarch64-static || true

# 注册 binfmt（debootstrap --foreign 后 second-stage 需要）
RUN update-binfmts --enable qemu-aarch64 2>/dev/null || true

WORKDIR /workspace

CMD ["/bin/bash"]
