#!/bin/sh
# Builds the PC version with error checking on and runs the tests. Needs: gcc, python, pip install pyte pexpect tzdata
set -e
cd "$(dirname "$0")/.."
mkdir -p build-pc
gcc -std=gnu11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR -Isrc -Ilittlefs -o build-pc/picoos-pc \
    tests/host.c src/shell.c src/clock.c src/files.c src/editor.c littlefs/lfs.c littlefs/lfs_util.c -lm
python3 tests/test.py build-pc/picoos-pc
