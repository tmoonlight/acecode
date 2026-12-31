# The build context is this directory. Neither checkout nor user home is sent.
FROM debian:bookworm-slim AS package
ARG TARGETARCH
ARG VERSION=1.0.63
COPY SHA256SUMS /tmp/SHA256SUMS
COPY artifacts/ /tmp/artifacts/
RUN set -eu; case "$TARGETARCH" in arm64) arch=arm64 ;; amd64) arch=x64 ;; *) exit 2 ;; esac; \
    cd /tmp/artifacts; archive="acecode-linux-$arch.tar.gz"; \
    if [ ! -f "$archive" ]; then \
      apt-get update && apt-get install -y --no-install-recommends ca-certificates curl; \
      curl --fail --location --retry 3 --proto '=https' -o "$archive" \
        "https://acecodedownload.b-cdn.net/v$VERSION/$archive"; \
    fi; \
    grep "  $archive$" /tmp/SHA256SUMS | sha256sum -c -; \
    mkdir /package; tar xzf "$archive" -C /package --strip-components=1 \
      "acecode-linux-$arch/acecode" "acecode-linux-$arch/share"; \
    chmod 755 /package/acecode

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates curl git libsecret-1-0 libstdc++6 python3 ripgrep \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --gid 10001 acecode \
    && useradd --uid 10001 --gid 10001 --create-home --shell /bin/bash acecode \
    && install -d -o acecode -g acecode -m 0700 /home/acecode/.acecode /workspace
COPY --from=package /package/ /opt/acecode/
COPY --chmod=755 health.sh /usr/local/bin/acecode-health
ENV HOME=/home/acecode PATH="/opt/acecode:${PATH}" LANG=C.UTF-8
USER 10001:10001
WORKDIR /workspace
HEALTHCHECK --start-period=20s --interval=15s --timeout=4s --retries=3 CMD ["acecode-health"]
ENTRYPOINT ["/opt/acecode/acecode"]
CMD ["daemon","--foreground","--cwd=/workspace","--port=12399","--run-dir=/run/acecode","--require-local-token"]
