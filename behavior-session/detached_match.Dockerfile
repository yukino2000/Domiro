# SPDX-License-Identifier: MIT
# Run from repository root. The named context contains only the pinned local .4 archives.
# docker build -f behavior-session/detached_match.Dockerfile --build-context toolchain=dist/toolchain-cache/linux-frame-tarballs -t domiro-detached-match:local .
# docker run --rm --init --network none --cap-drop ALL --security-opt no-new-privileges domiro-detached-match:local
ARG AUTHOR=domiro-offline-acceptance:gpu-opt-in
ARG RUNTIME=domiro-clean-runtime:local
FROM ${AUTHOR} AS author
COPY scripts/clean-behavior-author.py /opt/acceptance/
COPY behavior-session/detached_match_author.py behavior-session/detached_match_recorder.* behavior-session/parity_game.c behavior-session/parity_game_cpp.cpp behavior-session/parity_game.js /opt/acceptance/
COPY behavior-session/meshes/ /opt/acceptance/meshes/
COPY --from=toolchain / /opt/toolchain-archives/
RUN --network=none python3 -B /opt/acceptance/detached_match_author.py /opt/toolchain-archives /tmp/detached-match

FROM ${RUNTIME} AS compositor
RUN apt-get update && apt-get install -y --no-install-recommends sway grim && rm -rf /var/lib/apt/lists/*

FROM compositor AS consumer
RUN useradd --create-home --user-group --uid 2101 domirodelivered
COPY scripts/clean-behavior-consumer.py /opt/acceptance/
COPY behavior-session/detached_match_consumer.py /opt/acceptance/
COPY --from=author /tmp/detached-match/exports /opt/fixtures
ENV HOME=/home/domirodelivered GDK_BACKEND=wayland NO_AT_BRIDGE=1
USER domirodelivered
WORKDIR /tmp
CMD ["timeout","-k","5","100","python3","-B","-u","/opt/acceptance/detached_match_consumer.py"]
