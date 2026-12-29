#!/bin/bash
# build_mesa_tools.sh — инструменты Mesa для работы с GPU Intel на ПК.
#
# Эмулятора Haswell GPU не существует, поэтому всё, что можно проверить без
# ноутбука, проверяется инструментами самой Mesa (драйвер Intel из Linux):
#   elk_asm / elk_disasm — ассемблер и дизассемблер машинного кода EU gen4..gen8
#   ovdecode             — наш дамп команд GPU (tools/gpu/ovdecode.c) через
#                          декодер Mesa с XML-описаниями всех команд Haswell
#   aubinator            — то же для файлов .aub
# Сборка: build/mesa/{dist,src,b,venv}, без sudo (meson/ninja/mako — в venv).
# softpipe включён только потому, что без хоть какого-то драйвера OpenGL Mesa
# собирает NIR заглушкой, а ассемблеру нужен настоящий.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
VER=${MESA_VER:-26.2.4}
D=$ROOT/build/mesa
mkdir -p "$D/dist"
cd "$D"
if [ ! -x venv/bin/meson ]; then
    uv venv -q venv
    uv pip install -q --python venv/bin/python meson ninja mako pyyaml packaging
fi
export PATH=$D/venv/bin:$PATH
[ -f dist/mesa-$VER.tar.xz ] || curl -sSfL -o dist/mesa-$VER.tar.xz https://archive.mesa3d.org/mesa-$VER.tar.xz
if [ ! -d src ]; then
    tar xf dist/mesa-$VER.tar.xz
    mv mesa-$VER src
fi
# ovdecode — в дерево Mesa, рядом с aubinator (ему нужны её внутренние библиотеки)
ln -sf "$ROOT/tools/gpu/ovdecode.c" src/src/intel/tools/ovdecode.c
if ! grep -q "'ovdecode'" src/src/intel/tools/meson.build; then
    cat >> src/src/intel/tools/meson.build <<'EOF'

ovdecode = executable(
  'ovdecode',
  files('ovdecode.c'),
  dependencies : [idep_mesautil, dep_expat, dep_zlib, dep_dl, dep_thread, dep_m, idep_intel_dev,
                  idep_libintel_common, idep_libintel_tools],
  include_directories : [inc_include, inc_src, inc_intel],
  c_args : [intel_common_args, no_override_init_args],
  gnu_symbol_visibility : 'hidden',
  install : false
)
EOF
fi
if [ ! -f b/build.ninja ]; then
    (cd src && meson setup ../b -Dbuildtype=debugoptimized -Dplatforms= -Dgallium-drivers=softpipe \
        -Dvulkan-drivers= -Dtools=intel -Dllvm=disabled -Dglx=disabled -Degl=enabled -Dgbm=disabled \
        -Dgles1=disabled -Dgles2=disabled -Dopengl=true -Dvalgrind=disabled -Dlibunwind=disabled \
        -Dzstd=disabled -Dbuild-tests=false >/dev/null)
fi
ninja -C b src/intel/tools/ovdecode src/intel/tools/aubinator \
    src/intel/compiler/elk/elk_asm src/intel/compiler/elk/elk_disasm >/dev/null
mkdir -p "$D/bin"
for t in tools/ovdecode tools/aubinator compiler/elk/elk_asm compiler/elk/elk_disasm; do
    ln -sf "$D/b/src/intel/$t" "$D/bin/"
done
echo ">>> Инструменты Mesa: $D/bin (ovdecode, aubinator, elk_asm, elk_disasm)"
