# Build from the repository root. Image assembly downloads dependencies; the
# default acceptance command runs with `docker run --rm --network none IMAGE`.
# This exercises delivery without certifying a physical X11/Wayland session.
FROM oven/bun:1.3.13-debian@sha256:e95356cb8e1de62ad69ab3bd3584ba947013d27650a226804d2fc0af4e17dac2 AS bun
FROM rust:1.93.0-bookworm@sha256:d0a4aa3ca2e1088ac0c81690914a0d810f2eee188197034edf366ed010a2b382

RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential ca-certificates cmake pkg-config python3 util-linux \
      libgtk-3-dev libgtk-layer-shell-dev libx11-dev libwayland-dev \
      libegl-dev libopengl-dev libgl1-mesa-dri \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --create-home --user-group --uid 1000 domiro \
    && install -d -o domiro -g domiro /work
COPY --from=bun /usr/local/bin/bun /usr/local/bin/bun

ENV HOME=/home/domiro \
    CARGO_HOME=/home/domiro/.cargo \
    PATH=/home/domiro/.cargo/bin:/usr/local/cargo/bin:$PATH
USER domiro
WORKDIR /work
COPY --chown=domiro:domiro ui-layout/Cargo.toml ui-layout/Cargo.lock ./ui-layout/
COPY --chown=domiro:domiro ui-layout/src/lib.rs ./ui-layout/src/
RUN cargo fetch --locked --manifest-path ui-layout/Cargo.toml

ENV CARGO_NET_OFFLINE=true
COPY --chown=domiro:domiro . .
RUN --network=none bun run build:cli \
    && bun scripts/build-native.ts \
    && cmake -S packaging/sdk -B dist/build/native-behavior -DDOMIRO_SDK_DEV_SMOKE=ON \
    && cmake --build dist/build/native-behavior --target domiro-sdk-c --parallel 2

ENV DOMIRO_TEST_NATIVE_BEHAVIOR_LIBRARY=/work/dist/build/native-behavior/libdomiro-sdk-c.so
CMD ["sh","-ec","test \"$(id -u)\" -ne 0 && test -x dist/domiro-player && bun test cli && python3 runtime-host/smoke_test.py dist/domiro-host && bun scripts/delivery-smoke.ts"]
