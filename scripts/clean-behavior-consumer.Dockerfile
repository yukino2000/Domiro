# Run from the repository root using already available local base images.
# --build-context toolchain=<matched-current-tarball-dir>
# --build-arg DOMIRO_CLEAN_BEHAVIOR_VERSION=<candidate-version>
# --build-arg DOMIRO_THIN_SHA256=<reviewed digest> --build-arg DOMIRO_LINUX_SHA256=<reviewed digest>
# docker run --rm --network none --cap-drop ALL --security-opt no-new-privileges <clean-consumer-image>
ARG AUTHOR=domiro-behavior-author:local
ARG RUNTIME=domiro-clean-runtime:local
ARG NODE=domiro-toolchain-tested:local
FROM ${NODE} AS node
FROM ${AUTHOR} AS original-author
ARG DOMIRO_THIN_SHA256
ARG DOMIRO_LINUX_SHA256
ARG DOMIRO_CLEAN_BEHAVIOR_VERSION
ENV DOMIRO_CLEAN_BEHAVIOR_VERSION=${DOMIRO_CLEAN_BEHAVIOR_VERSION}
COPY --from=node /tmp/toolnode/node-v22.16.0-linux-x64 /opt/node/
COPY scripts/clean-behavior-author.py /opt/acceptance/
COPY --from=toolchain / /opt/toolchain-archives/
RUN --network=none PATH=/opt/node/bin:$PATH DOMIRO_CLEAN_BEHAVIOR_AUTHOR=1 \
    python3 -B /opt/acceptance/clean-behavior-author.py /opt/toolchain-archives /tmp/clean-behavior

FROM ${RUNTIME} AS consumer-base
RUN useradd --create-home --user-group --uid 2101 domirodelivered
COPY scripts/clean-behavior-consumer.py /opt/acceptance/
ENV HOME=/home/domirodelivered GDK_BACKEND=x11 NO_AT_BRIDGE=1
USER domirodelivered
WORKDIR /tmp
CMD ["timeout","-k","5","90","xvfb-run","-a","-s","-screen 0 1024x768x24 -nolisten tcp","python3","-B","-u","/opt/acceptance/clean-behavior-consumer.py"]

FROM consumer-base AS original-consumer
COPY --from=original-author --chown=0:0 /tmp/clean-behavior/npm/exports /opt/fixtures/npm
COPY --from=original-author --chown=0:0 /tmp/clean-behavior/bun/exports /opt/fixtures/bun
