#!/usr/bin/env bash

name=$1

DIR_PREFIX=osprey-speculation

upper_dir=${DIR_PREFIX}-upper-$name
work_dir=${DIR_PREFIX}-work-$name
merged_dir=${DIR_PREFIX}-merged-$name

mkdir -p $upper_dir
mkdir -p $work_dir
mkdir -p $merged_dir

strace mount -t overlay overlay -olowerdir=/,upperdir=$upper_dir,workdir=$work_dir $merged_dir
