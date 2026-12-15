# Build the author image first, then copy only the exported app to a clean consumer.
ARG AUTHOR=domiro-offline-acceptance:current
FROM ${AUTHOR} AS author
RUN --network=none bun scripts/card-project.ts /tmp/card result --motion-only && dist/domiro build --project /tmp/card --output /tmp/release

FROM debian:bookworm-slim@sha256:e67eeead736ff7bbe258ef088bff683635c561b1fcfefad0806c1df4ab49ce0e AS runtime
# Runtime libraries; Python, Xvfb and xauth are the headless acceptance driver, not app payload.
RUN --mount=type=cache,id=domiro-consumer-debs,target=/var/cache/apt/archives,sharing=locked \
    printf '%s\n' 'deb http://ftp.debian.org/debian bookworm main' 'deb http://deb.debian.org/debian-security bookworm-security main' > /tmp/consumer.list \
    && apt_opts='-o Dir::Etc::sourcelist=/tmp/consumer.list -o Dir::Etc::sourceparts=- -o Acquire::Retries=3 -o Acquire::http::Pipeline-Depth=0' \
    && apt-get $apt_opts update && apt-get $apt_opts install -y --no-install-recommends libgtk-3-0 libgtk-layer-shell0 libegl1 libopengl0 python3 xvfb xauth \
    && rm -rf /var/lib/apt/lists/* && useradd -m consumer

FROM runtime AS verification
COPY --from=author /tmp/release /opt/card
COPY scripts/linux-consumer-smoke.py /opt/check.py
COPY behavior-session/cost/panel_latency.py /opt/panel_latency.py
USER consumer
CMD ["timeout","-k","2","30","xvfb-run","-a","-s","-screen 0 1280x800x24 -nolisten tcp","python3","-u","/opt/check.py","/opt/card"]
