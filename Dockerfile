# ZeroBounce C++ API – test image (CMake + Google Test)
# Same Ubuntu release as the ubuntu-latest CI runner (ubuntu-26.04).
# The base is pinned by digest (the multi-arch index of ubuntu:26.04); Dependabot moves it.
FROM ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    git \
    libssl-dev \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY . .

RUN cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build \
    && ctest --test-dir build --output-on-failure

RUN useradd --uid 65532 --create-home --shell /usr/sbin/nologin zbtest \
    && chown -R zbtest:zbtest /app

USER zbtest

CMD ["ctest", "--test-dir", "build", "--output-on-failure"]
