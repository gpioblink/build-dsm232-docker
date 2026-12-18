FROM dsm232-security-auditor:local
RUN apt-get update && apt-get install -y --no-install-recommends qemu-user-static \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /work
