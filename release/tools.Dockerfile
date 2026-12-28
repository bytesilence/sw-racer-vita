# Tools image for release/build_vpk.sh: Python with the pinned packages, git, patch and innoextract.
#
# It is based on the same pinned VitaSDK image that builds the VPK, so it adds only a small layer on top of an image
# that is downloaded anyway. build_vpk.sh builds it once (network access needed) and tags it with a checksum of this
# file, release/requirements.txt and the base image, so a change here builds it again. Nothing from your game goes in.
# build_vpk.sh always passes the pinned image (release/tools.sh).
ARG VITASDK_IMAGE=vitasdk/vitasdk
FROM ${VITASDK_IMAGE}

RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends ca-certificates innoextract python3-venv \
 && rm -rf /var/lib/apt/lists/*

# Exact versions: the generated code depends on capstone and unicorn. Pillow only makes the LiveArea images.
COPY requirements.txt /opt/racer-tools-requirements.txt
RUN python3 -m venv /opt/racer-tools \
 && /opt/racer-tools/bin/pip install --no-cache-dir --disable-pip-version-check \
        -r /opt/racer-tools-requirements.txt "pillow==11.3.0"

ENV PATH=/opt/racer-tools/bin:$PATH PYTHONDONTWRITEBYTECODE=1 HOME=/tmp
