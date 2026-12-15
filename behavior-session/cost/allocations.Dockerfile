# SPDX-License-Identifier: MIT
# From repository root (the base is the locally built Linux acceptance image).
# Assemble with network access for locked engine inputs; measure offline.
# docker build -f behavior-session/cost/allocations.Dockerfile -t domiro-cost-dhat:local .
# docker run --rm --init --network none --cap-drop ALL --security-opt no-new-privileges domiro-cost-dhat:local
ARG BASE=domiro-offline-acceptance:gpu-opt-in
FROM ${BASE}
USER root
RUN apt-get update -qq \
    && apt-get --no-install-recommends --yes --print-uris install valgrind=1:3.19.0-1 > /tmp/dhat-fetch-plan \
    && python3 -c "import pathlib,shlex; rows=[shlex.split(x) for x in pathlib.Path('/tmp/dhat-fetch-plan').read_text().splitlines() if x.startswith(chr(39))]; assert rows and sum(int(r[2]) for r in rows)<=30_000_000, rows" \
    && apt-get --no-install-recommends --yes --download-only install valgrind=1:3.19.0-1 \
    && dpkg-deb -f /var/cache/apt/archives/valgrind_*.deb Installed-Size \
    && python3 -c "import pathlib,subprocess; rows=list(pathlib.Path('/var/cache/apt/archives').glob('*.deb')); assert rows and sum(int(subprocess.check_output(['dpkg-deb','-f',p,'Installed-Size'])) for p in rows)*1024<=120_000_000, rows" \
    && apt-get --no-install-recommends --yes --no-download install valgrind=1:3.19.0-1 \
    && apt-get clean && rm -rf /var/lib/apt/lists/* /tmp/dhat-fetch-plan
USER domiro
COPY --chown=domiro:domiro . /src/
RUN export CARGO_NET_OFFLINE=false \
    && cmake -S /src/js-host -B /tmp/cost -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=OFF -DDOMIRO_ENGINE=js -DDOMIRO_BUILD_BEHAVIOR_COMPONENT=ON -DDOMIRO_BUILD_BEHAVIOR_COST=ON \
    && cmake --build /tmp/cost --target domiro-behavior-cost domiro-behavior-runtime --parallel 4
ENV CARGO_NET_OFFLINE=true
WORKDIR /tmp
CMD ["sh","-ec","test $(id -u) -ne 0; cmake --build /tmp/cost --target domiro-behavior-cost-report --parallel 4; python3 -B /src/behavior-session/cost/allocations.py /tmp/cost/behavior-session/cost/RelWithDebInfo/bin/domiro-behavior-cost"]
