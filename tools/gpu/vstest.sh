#!/bin/sh
# Собрать gputest на ПК с программной моделью ov_gpu_frame (vsref.c) и
# прогнать «gputest vs»: проверка самого теста и раскладки констант до ноутбука.
# Запуск из корня: sh tools/gpu/vstest.sh [кадров]
set -e
mkdir -p build/gpu
gcc -O2 -g -fsanitize=address,undefined -Wall -Wextra -Wno-unused-function \
    -I tools/gpu/host -o build/gpu/gputest_host src/programs/gputest.c tools/gpu/vsref.c -lm
GPUTEST_ARG="vs ${1:-20}" build/gpu/gputest_host
