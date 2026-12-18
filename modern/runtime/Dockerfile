FROM dsm232-modern-builder:local
RUN apt-get update && apt-get install -y --no-install-recommends qemu-user-static busybox-static \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /work
CMD ["python3", "modern/runtime/audit.py"]
