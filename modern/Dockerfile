FROM ubuntu:24.04
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential gcc-arm-linux-gnueabi libc6-dev-armel-cross \
    bison flex bc libssl-dev libelf-dev device-tree-compiler \
    curl ca-certificates xz-utils bzip2 python3 cpio u-boot-tools kmod pkg-config \
    libxml2-dev libicu-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /work
CMD ["/bin/bash", "/work/modern/build.sh"]
