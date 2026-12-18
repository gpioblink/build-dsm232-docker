FROM dsm232-modern-builder:local
RUN apt-get update && apt-get install -y --no-install-recommends qemu-user-static \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /work
CMD ["python3", "modern/tests/display/run.py"]
