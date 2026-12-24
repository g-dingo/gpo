# syntax=docker/dockerfile:1
FROM debian:trixie-slim AS cpp
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential ca-certificates cmake ninja-build python3-venv libssl-dev \
    && rm -rf /var/lib/apt/lists/* \
    && python3 -m venv /opt/conan && /opt/conan/bin/pip install --no-cache-dir conan==2.35.0
ENV PATH="/opt/conan/bin:${PATH}"
WORKDIR /src
COPY conan_local_packages/corral conan_local_packages/corral
RUN conan export conan_local_packages/corral
COPY conanfile.txt .
RUN conan profile detect && conan install . -of build -s compiler.cppstd=23 --build=missing -c tools.build:jobs=3
COPY CMakeLists.txt .
COPY cmake cmake
COPY src src
COPY logging logging
COPY web web
COPY tests/unit.cpp tests/unit.cpp
ARG GPO_REVISION
ARG GPO_REVISION_DATE
RUN cmake -S . -B build -DGPO_REVISION="$GPO_REVISION" -DGPO_REVISION_DATE="$GPO_REVISION_DATE" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake \
    && cmake --build build -j 2 && ctest --test-dir build --output-on-failure

# Optional checks use the same Conan graph as the release build.
FROM cpp AS native-checks
RUN cmake -S . -B checks -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS_RELEASE="-O1 -g1 -DNDEBUG" -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DGPO_SANITIZE=ON -DCMAKE_TOOLCHAIN_FILE=/src/build/conan_toolchain.cmake

FROM native-checks AS sanitizers
RUN cmake --build checks -j 2 && UBSAN_OPTIONS=halt_on_error=1 ctest --test-dir checks --output-on-failure

FROM native-checks AS tidy
RUN apt-get update && apt-get install -y --no-install-recommends clang-tidy
COPY .clang-tidy .
RUN run-clang-tidy -p checks -j 2 -quiet

FROM rust:1.100.1-trixie AS rust
RUN apt-get update && apt-get install -y --no-install-recommends \
    git clang libclang-dev bison pkg-config && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY parser/Cargo.toml parser/Cargo.lock ./
RUN mkdir -p src && touch src/main.rs && cargo fetch --locked
COPY parser/src src
COPY parser/tests tests
COPY fixtures /fixtures
ENV CARGO_BUILD_JOBS=3 CARGO_PROFILE_RELEASE_OPT_LEVEL=1 CARGO_PROFILE_RELEASE_STRIP=symbols
RUN rustup component add clippy \
    && cargo clippy --locked --all-targets --release -- -D warnings -W clippy::pedantic \
    && cargo build --locked --release && cargo test --locked --release

FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates openssl git mercurial cvs curl rsync tar gzip libstdc++6 python3-venv bash \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --uid 10001 --create-home --shell /usr/sbin/nologin gpo \
    && install -d -o gpo -g gpo /state /output /logs
RUN python3 -m venv /opt/qa \
    && /opt/qa/bin/pip install --no-cache-dir pkgcheck==0.10.49
ENV PATH="/opt/qa/bin:${PATH}"
COPY --chmod=755 scripts/qa.py /usr/local/bin/gpo-qa
COPY --from=cpp /src/build/gpo /src/build/gpo-sync /usr/local/bin/
COPY --from=rust /src/target/release/gpo-scan /usr/local/bin/
COPY --chmod=755 scripts/job.sh /usr/local/bin/gpo-job
USER 10001:10001
WORKDIR /home/gpo
ENV GPO_LOG_FILE=/logs/logs.txt
EXPOSE 8080
CMD ["gpo","serve"]
