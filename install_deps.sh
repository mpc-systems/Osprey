#!/usr/bin/env bash

# Example usage: ./install_deps.sh --install-osprey-deps --install-utils

for flag in $1 $2 $3; do
    case $flag in
    --install-osprey-deps)
        sudo apt update
        sudo apt install -y make build-essential clang
        sudo apt install -y libboost-all-dev
        ;;

    --install-utils)
        sudo apt update
        sudo apt install -y clang-format libbenchmark-dev
        ;;
    --set-vma-limit)
        echo 1048576 | sudo tee /proc/sys/vm/max_map_count
        ;;
    *)
        echo "Unknown command-line flag" $flag
        ;;
    esac
done
