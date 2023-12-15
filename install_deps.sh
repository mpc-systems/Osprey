#!/usr/bin/env bash

# Example usage: ./install_deps.sh --install-osprey-deps --install-utils

for flag in $1 $2
do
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
        *)
            echo "Unknown command-line flag" $flag
    esac
done
