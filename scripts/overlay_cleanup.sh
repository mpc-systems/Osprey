#!/usr/bin/env bash

DIR_PREFIX=osprey-speculation

for dir in ${DIR_PREFIX}-merged*; do
    if [ -d $dir ]; then
        umount $dir
    fi
done

rm -rf ${DIR_PREFIX}*
