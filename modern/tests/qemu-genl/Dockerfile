FROM dsm232-runtime-checker:local
RUN apt-get update && apt-get install -y --no-install-recommends \
    ninja-build meson python3-venv libglib2.0-dev libpixman-1-dev libpcre2-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /work
