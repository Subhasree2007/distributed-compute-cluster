#!/bin/sh
# Builds the worker test programs into /tmp/osn_tests, where the "nobody"
# user can run them (your home directory may not be readable by nobody).
# Usage: sh tests/m2/build.sh
set -e
cd "$(dirname "$0")"
mkdir -p /tmp/osn_tests
for f in *.c; do
    gcc -Wall -Wextra -O0 -o "/tmp/osn_tests/${f%.c}" "$f"
done
chmod 755 /tmp/osn_tests /tmp/osn_tests/*
ls /tmp/osn_tests
