# NextGenM Server als Container:
#   docker build -t nextgenm .
#   docker run -d --name nextgenm -p 27450:27450/udp nextgenm
# Eigene Konfiguration: -v ./server.toml:/etc/nextgenm/server.toml:ro
FROM rust:1-slim AS build
WORKDIR /src
COPY Cargo.toml Cargo.lock ./
COPY protocol protocol
COPY server server
COPY deploy deploy
RUN cargo build --release -p ngm-server

FROM debian:stable-slim
RUN useradd --system --no-create-home nextgenm && mkdir -p /etc/nextgenm
COPY --from=build /src/target/release/ngm-server /usr/local/bin/ngm-server
RUN ngm-server --print-config > /etc/nextgenm/server.toml
USER nextgenm
EXPOSE 27450/udp
ENTRYPOINT ["ngm-server", "--config", "/etc/nextgenm/server.toml"]
