# syntax=docker/dockerfile:1
FROM gentoo/portage:latest@sha256:74a988afad52fdce59bcc210be6fdf2824e178dc3a55e03510a6005013732d41 AS tree
FROM gentoo/stage3:amd64-hardened-openrc-20261221@sha256:f7a38033c17b81538ccc157e86cd8a0aba86b9141969d5bb1c116b0bdc7c8f15 AS hardened
# Mount the tree only during emerge. Keep Portage's package signature checks.
RUN --mount=from=tree,source=/var/db/repos/gentoo,target=/var/db/repos/gentoo \
    --mount=type=cache,target=/var/cache/binpkgs,sharing=locked \
    --mount=type=cache,target=/var/cache/distfiles,sharing=locked \
    mkdir -p /etc/portage/package.accept_keywords /etc/portage/binrepos.conf \
    && echo 'sys-devel/gcc:16 ~amd64' > /etc/portage/package.accept_keywords/gpo \
    && printf '[gpo-hardened]\npriority = 100\nsync-uri = https://distfiles.gentoo.org/releases/amd64/binpackages/23.0/x86-64_hardened/\n' > /etc/portage/binrepos.conf/gpo.conf \
    && emerge --getbinpkg --jobs=2 --noreplace sys-devel/gcc:16 dev-python/virtualenv net-misc/curl app-misc/ca-certificates \
    && gcc-config "$(portageq envvar CHOST)-16" \
    && . /etc/profile \
    && test "$(g++ -dumpversion)" = 16 \
    && g++ -v 2>&1 | grep -q -- '--enable-default-pie'

FROM hardened AS cpp-tools
RUN --mount=from=tree,source=/var/db/repos/gentoo,target=/var/db/repos/gentoo \
    --mount=type=cache,target=/var/cache/binpkgs,sharing=locked \
    emerge --getbinpkg --jobs=2 --noreplace dev-build/cmake dev-build/ninja dev-libs/openssl \
    && virtualenv /opt/conan && /opt/conan/bin/pip install --no-cache-dir conan==2.35.0
ENV PATH="/opt/conan/bin:${PATH}"
WORKDIR /src

# No application source or revision in the LLVM cache key.
FROM cpp-tools AS llvm
RUN --mount=from=tree,source=/var/db/repos/gentoo,target=/var/db/repos/gentoo \
    --mount=type=cache,target=/var/cache/binpkgs,sharing=locked \
    --mount=type=cache,target=/var/cache/distfiles,sharing=locked \
    emerge --getbinpkg --jobs=2 llvm-core/clang

FROM cpp-tools AS cpp-source
ENV CONAN_HOME=/root/.conan2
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

FROM cpp-source AS cpp
ARG GPO_REVISION
ARG GPO_REVISION_DATE
RUN cmake -S . -B build -DGPO_REVISION="$GPO_REVISION" -DGPO_REVISION_DATE="$GPO_REVISION_DATE" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake \
    && cmake --build build -j 2 && ctest --test-dir build --output-on-failure

# Optional checks use the same Conan graph as the release build.
FROM cpp-source AS native-checks
RUN cmake -S . -B checks -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS_RELEASE="-O1 -g1 -DNDEBUG" -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DGPO_SANITIZE=ON -DCMAKE_TOOLCHAIN_FILE=/src/build/conan_toolchain.cmake

FROM native-checks AS sanitizers
RUN cmake --build checks -j 2 && UBSAN_OPTIONS=halt_on_error=1 ctest --test-dir checks --output-on-failure

FROM llvm AS tidy
COPY .clang-tidy /.clang-tidy
SHELL ["/bin/bash", "-o", "pipefail", "-c"]
# Keep the absolute paths recorded in checks/compile_commands.json.
RUN --mount=from=native-checks,source=/src,target=/src \
    --mount=from=native-checks,source=/root/.conan2,target=/root/.conan2 \
    find src logging -name '*.cpp' -exec clang-tidy -p checks --quiet {} + 2>&1 | tee /clang-tidy.log

FROM scratch AS tidy-report
COPY --from=tidy /clang-tidy.log /clang-tidy.log

FROM hardened AS rust
RUN --mount=from=tree,source=/var/db/repos/gentoo,target=/var/db/repos/gentoo \
    --mount=type=cache,target=/var/cache/binpkgs,sharing=locked \
    emerge --getbinpkg --jobs=2 --noreplace dev-vcs/git sys-devel/bison dev-util/pkgconf \
    && virtualenv /opt/bindgen && /opt/bindgen/bin/pip install --no-cache-dir libclang==18.1.1 \
    && ln -s /opt/bindgen/lib/python*/site-packages/clang/native /opt/libclang
ENV LIBCLANG_PATH=/opt/libclang CARGO_HOME=/opt/cargo RUSTUP_HOME=/opt/rustup PATH="/opt/cargo/bin:${PATH}"
RUN curl -fsS https://static.rust-lang.org/rustup/archive/1.28.2/x86_64-unknown-linux-gnu/rustup-init -o rustup-init \
    && echo '20a06e644b0d9bd2fbdbfd52d42540bdde820ea7df86e92e533c073da0cdd43c  rustup-init' | sha256sum -c - \
    && chmod +x rustup-init && ./rustup-init -y --profile minimal --default-toolchain 1.100.1 --no-modify-path
WORKDIR /src
COPY parser/Cargo.toml parser/Cargo.lock ./
RUN mkdir -p src && touch src/main.rs && cargo fetch --locked
COPY parser/src src
COPY parser/tests tests
COPY fixtures /fixtures
ENV CARGO_BUILD_JOBS=3 CARGO_PROFILE_RELEASE_OPT_LEVEL=1 CARGO_PROFILE_RELEASE_STRIP=symbols
RUN export BINDGEN_EXTRA_CLANG_ARGS="-isystem $(gcc -print-file-name=include)" \
    && rustup component add clippy \
    && cargo clippy --locked --all-targets --release -- -D warnings -W clippy::pedantic \
    && cargo build --locked --release && cargo test --locked --release

FROM hardened AS runtime
# The loopback transport suite serves its own CVS repository.
ARG GPO_CVS_SERVER=0
RUN if [ "$GPO_CVS_SERVER" = 1 ]; then \
        mkdir -p /etc/portage/package.use && \
        echo 'dev-vcs/cvs server' > /etc/portage/package.use/gpo-cvs; \
    fi
RUN --mount=from=tree,source=/var/db/repos/gentoo,target=/var/db/repos/gentoo \
    --mount=type=cache,target=/var/cache/binpkgs,sharing=locked \
    --mount=type=cache,target=/var/cache/distfiles,sharing=locked \
    emerge --getbinpkg --jobs=2 --noreplace dev-perl/Gentoo-PerlMod-Version dev-vcs/git dev-vcs/mercurial dev-vcs/cvs net-misc/rsync dev-libs/openssl \
    && virtualenv /opt/qa && /opt/qa/bin/pip install --no-cache-dir 'pkgcheck[network]==0.10.50' \
    && rm -rf /usr/libexec/gcc /usr/include /usr/share/doc /usr/share/man /usr/share/info \
    && useradd --uid 10001 --create-home --shell /sbin/nologin gpo \
    && install -d -o gpo -g gpo /state /output /logs /qa /offline-qa
RUN if [ "$GPO_CVS_SERVER" = 1 ]; then \
        cvs --help-commands 2>&1 | grep -Eq '^[[:space:]]*pserver[[:space:]]' || \
        { echo 'CI requires dev-vcs/cvs with USE=server for the loopback pserver test' >&2; exit 1; }; \
    fi
ENV PATH="/opt/qa/bin:${PATH}"
COPY --chmod=755 scripts/qa.py scripts/qa_network.py scripts/qa_proxy.py /usr/local/bin/
RUN ln -s qa.py /usr/local/bin/gpo-qa
COPY --from=cpp /src/build/gpo /src/build/gpo-sync /usr/local/bin/
COPY --from=rust /src/target/release/gpo-scan /usr/local/bin/
COPY --chmod=755 scripts/job.sh /usr/local/bin/gpo-job
USER 10001:10001
WORKDIR /home/gpo
ENV HOME=/home/gpo GPO_PKGCHECK_PERL=1
RUN gpo-sync --jobs 0 2>&1 | grep -q "Expected a positive integer" \
    && gpo-scan --probe 2>&1 | grep -q "invalid argument: --probe" \
    && GPO_PORT=invalid gpo index 2>&1 | grep -q "Invalid GPO_PORT" \
    && perl -MGentoo::PerlMod::Version -e 1 \
    && pkgcheck --version && git --version && hg --version && cvs --version && rsync --version
ENV GPO_LOG_FILE=/logs/logs.txt
EXPOSE 8080
CMD ["gpo","serve"]
