# From repository root. No source or author tooling is copied from the author stage.
# docker build -f scripts/imported-gltf-consumer.Dockerfile -t domiro-imported-t08:local .
# docker run --rm --network none --cap-drop ALL --security-opt no-new-privileges domiro-imported-t08:local
ARG AUTHOR=domiro-offline-acceptance:gpu-opt-in
ARG RUNTIME=domiro-clean-runtime:local
FROM ${AUTHOR} AS author
COPY scripts/imported-gltf-author.ts scripts/imported-gltf-fixture.ts /opt/imported-acceptance/
RUN --network=none LIBGL_ALWAYS_SOFTWARE=1 bun /opt/imported-acceptance/imported-gltf-author.ts /work/dist/domiro /tmp/imported-gltf

FROM ${RUNTIME} AS consumer
COPY scripts/imported-gltf-consumer.py scripts/clean-behavior-consumer.py /opt/acceptance/
COPY --from=author --chown=0:0 /tmp/imported-gltf/export /opt/imported
ENV HOME=/home/consumer GDK_BACKEND=x11 NO_AT_BRIDGE=1 LIBGL_ALWAYS_SOFTWARE=1
USER consumer
WORKDIR /tmp
CMD ["timeout","-k","4","35","xvfb-run","-a","-s","-screen 0 1024x768x24 -nolisten tcp","python3","-B","-u","/opt/acceptance/imported-gltf-consumer.py"]
