FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    gcc libc6-dev librabbitmq-dev libmicrohttpd-dev libjson-c-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY broker.h broker.c manager.c worker.c ./
RUN gcc -std=c11 -D_POSIX_C_SOURCE=200809L -O2 -Wall -Wextra -Wpedantic \
    manager.c broker.c -o manager -lrabbitmq -lmicrohttpd -ljson-c && \
    gcc -std=c11 -D_POSIX_C_SOURCE=200809L -O2 -Wall -Wextra -Wpedantic \
    worker.c broker.c -o worker -lrabbitmq

FROM debian:bookworm-slim AS runtime
RUN apt-get update && apt-get install -y --no-install-recommends \
    librabbitmq4 libmicrohttpd12 libjson-c5 && rm -rf /var/lib/apt/lists/*

FROM runtime AS manager
COPY --from=build /app/manager /usr/local/bin/manager
EXPOSE 8080
CMD ["manager"]

FROM runtime AS worker
COPY --from=build /app/worker /usr/local/bin/worker
CMD ["worker"]
