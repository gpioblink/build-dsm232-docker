FROM dsm232-modern-builder:local
RUN apt-get update && apt-get install -y --no-install-recommends python3-venv \
    && rm -rf /var/lib/apt/lists/* \
    && python3 -m venv /opt/security-tests \
    && /opt/security-tests/bin/pip install --no-cache-dir unicorn==2.1.4 pyelftools==0.32
ENV PATH="/opt/security-tests/bin:${PATH}"
WORKDIR /work
