# Linux x86_64 host for the QNX SDP 8.0 tools. The SDP itself lives on the qnx-home volume at /root/qnx800.
FROM --platform=linux/amd64 ubuntu:24.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    ca-certificates tar gzip unzip file python3 make xxd cpio bc openssh-client && rm -rf /var/lib/apt/lists/*
