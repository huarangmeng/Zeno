#!/usr/bin/env bash
# 从 GitHub Release 获取/生成当前宿主平台的引导种子。
# 产物写入 <root>/out/seed-bootstrap/{zeno,libzeno-runtime.a,libzeno-runtime.bc}。

seed_store_release_url() {
    local asset="$1"
    printf 'https://github.com/huarangmeng/Zeno/releases/download/bootstrap-seed/%s\n' "$asset"
}

fetch_release_seed() {
    local root="$1"
    local target=""
    case "$(uname -s)-$(uname -m)" in
        Darwin-arm64) target="aarch64-darwin" ;;
        Linux-x86_64) target="linux-x86_64" ;;
        *) return 1 ;;
    esac
    local dest="$root/out/seed-bootstrap"
    local ir_dir="$root/out/seed-bootstrap-ir"
    mkdir -p "$dest" || return 1

    local seed_url
    seed_url="$(seed_store_release_url "zeno-${target}.tar.gz")"
    if curl -fsSL --retry 2 "$seed_url" -o "$dest/seed.tar.gz" >/dev/null 2>&1; then
        rm -f "$dest/zeno" "$dest/libzeno-runtime.a" "$dest/libzeno-runtime.bc"
        if tar -xzf "$dest/seed.tar.gz" -C "$dest"; then
            rm -f "$dest/seed.tar.gz"
            if [[ -x "$dest/zeno" && -f "$dest/libzeno-runtime.a" ]]; then
                return 0
            fi
        fi
        rm -f "$dest/seed.tar.gz"
    fi

    if [[ "$target" == "linux-x86_64" ]]; then
        local ir_url clang_bin
        ir_url="$(seed_store_release_url "bootstrap-linux-x86_64-ir.tar.xz")"
        clang_bin="${ZENO_LLVM_CLANG:-clang}"
        rm -rf "$ir_dir"
        mkdir -p "$ir_dir" "$dest" || return 1
        if ! curl -fsSL --retry 2 "$ir_url" -o "$dest/bootstrap-ir.tar.xz" >/dev/null 2>&1; then
            rm -rf "$ir_dir" "$dest/bootstrap-ir.tar.xz"
            return 1
        fi
        if ! tar -xJf "$dest/bootstrap-ir.tar.xz" -C "$ir_dir"; then
            rm -rf "$ir_dir" "$dest/bootstrap-ir.tar.xz"
            return 1
        fi
        if ! "$clang_bin" -Wno-override-module -x ir "$ir_dir/runtime.ll" \
            -c -O3 -o "$dest/runtime.o"; then
            rm -rf "$ir_dir" "$dest/bootstrap-ir.tar.xz"
            return 1
        fi
        if ! ar rcs "$dest/libzeno-runtime.a" "$dest/runtime.o"; then
            rm -rf "$ir_dir" "$dest/bootstrap-ir.tar.xz"
            return 1
        fi
        "$clang_bin" -Wno-override-module -x ir "$ir_dir/runtime.ll" \
            -c -O3 -flto=thin -o "$dest/libzeno-runtime.bc" || true
        if ! "$clang_bin" -Wno-override-module -x ir "$ir_dir/compiler.ll" \
            -c -O3 -o "$dest/compiler.o"; then
            rm -rf "$ir_dir" "$dest/bootstrap-ir.tar.xz"
            return 1
        fi
        if ! "$clang_bin" "$dest/compiler.o" "$dest/libzeno-runtime.a" \
            -pthread -ldl -lm -o "$dest/zeno"; then
            rm -rf "$ir_dir" "$dest/bootstrap-ir.tar.xz"
            return 1
        fi
        chmod +x "$dest/zeno"
        rm -rf "$ir_dir" "$dest/runtime.o" "$dest/compiler.o" "$dest/bootstrap-ir.tar.xz"
        if [[ -x "$dest/zeno" && -f "$dest/libzeno-runtime.a" ]]; then
            return 0
        fi
    fi
    return 1
}
