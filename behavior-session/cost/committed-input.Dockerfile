# SPDX-License-Identifier: MIT
# From repo root, with both existing local images:
# docker build --pull=false --network none -f behavior-session/cost/committed-input.Dockerfile -t domiro-committed-input:local .
# Generate the fixture with --prepare. Use the current Linux author CLI with a
# verified js extension (preverified cache or a pinned local mirror if offline)
# to build it, then pass only the finished app to --app in the offline consumer.
# No release approval record is required. Keep older measurements with their
# original app and engine.
ARG XLIBS=domiro-offline-acceptance:property
ARG CONSUMER=domiro-clean-behavior:local
FROM ${XLIBS} AS xlibs
FROM ${CONSUMER}
COPY --from=xlibs /usr/lib/x86_64-linux-gnu/libXtst.so.6.1.0 /opt/acceptance/libXtst.so.6
COPY behavior-session/cost/panel_latency.py behavior-session/cost/committed_input_latency.py /opt/acceptance/
COPY behavior-session/meshes/triangle.mesh /opt/meshes/triangle.mesh
ENTRYPOINT ["timeout","-k","5","130","python3","-B","/opt/acceptance/committed_input_latency.py"]
