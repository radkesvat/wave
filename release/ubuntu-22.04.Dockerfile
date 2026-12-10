FROM ubuntu:22.04@sha256:b000e69a50ff940390233025e7a337fb8469b509e2334fa4d018ac30f3e18cdb AS jammy

FROM jammy AS build
COPY apt-mirrors.txt /tmp/wave-apt-mirrors.txt
RUN if [ -s /tmp/wave-apt-mirrors.txt ]; then \
        install -m 0644 /tmp/wave-apt-mirrors.txt /etc/apt/apt-mirrors.txt; \
        sed -i \
            -e 's|http://archive.ubuntu.com/ubuntu|mirror+file:/etc/apt/apt-mirrors.txt|g' \
            -e 's|http://security.ubuntu.com/ubuntu|mirror+file:/etc/apt/apt-mirrors.txt|g' \
            /etc/apt/sources.list; \
    fi \
    && apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates curl g++ libssl-dev ninja-build zip \
    && rm -rf /var/lib/apt/lists/* /etc/apt/apt-mirrors.txt /tmp/wave-apt-mirrors.txt

# Jammy's CMake 3.22 is older than Wave's minimum.
RUN set -eu; \
    version=4.5.1; \
    arch=$(uname -m); \
    case "$arch" in \
        x86_64) checksum=83b71181fb62b4fe8f26067a9321448572e7a43bd04ff6c7f54a24c33698f16d ;; \
        aarch64) checksum=3bec208f11ed96c173032eeaf97937c54dd246acefee22acd7794a6b4e70d536 ;; \
        *) printf 'Unsupported build architecture: %s\n' "$arch" >&2; exit 1 ;; \
    esac; \
    archive="cmake-$version-linux-$arch.tar.gz"; \
    curl -q --proto '=https' --proto-redir '=https' -fsSL --retry 3 \
        "https://github.com/Kitware/CMake/releases/download/v$version/$archive" -o "/tmp/$archive"; \
    printf '%s  %s\n' "$checksum" "/tmp/$archive" | sha256sum --check --strict; \
    tar -xzf "/tmp/$archive" --strip-components=1 -C /usr/local; \
    rm -- "/tmp/$archive"

FROM jammy AS smoke
COPY apt-mirrors.txt /tmp/wave-apt-mirrors.txt
RUN if [ -s /tmp/wave-apt-mirrors.txt ]; then \
        install -m 0644 /tmp/wave-apt-mirrors.txt /etc/apt/apt-mirrors.txt; \
        sed -i \
            -e 's|http://archive.ubuntu.com/ubuntu|mirror+file:/etc/apt/apt-mirrors.txt|g' \
            -e 's|http://security.ubuntu.com/ubuntu|mirror+file:/etc/apt/apt-mirrors.txt|g' \
            /etc/apt/sources.list; \
    fi \
    && apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        acl curl dbus gcc libc6-dev libssl3 libstdc++6 python3 sudo systemd unzip zip \
    && rm -rf /var/lib/apt/lists/* /etc/apt/apt-mirrors.txt /tmp/wave-apt-mirrors.txt \
    && useradd --create-home --shell /bin/bash wave-smoke \
    && printf 'wave-smoke ALL=(ALL:ALL) NOPASSWD: ALL\n' > /etc/sudoers.d/wave-smoke \
    && chmod 0440 /etc/sudoers.d/wave-smoke

ENV container=docker
STOPSIGNAL SIGRTMIN+3
CMD ["/lib/systemd/systemd"]
