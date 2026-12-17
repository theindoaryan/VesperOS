#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# Serve the repo over plain HTTP on your LAN (VesperOS has TCP + HTTP now, but not TLS yet, so https:// cannot be used).
# On VesperOS:  vpkg repo http://<this-machine-ip>:8000/x86_64   then   vpkg update   and   vpkg install hello
cd "$(dirname "$0")/../repo" && echo "serving $(pwd) on port 8000 ..." && exec python3 -m http.server 8000
