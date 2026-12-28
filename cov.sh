#!/bin/bash


set -eu

make clean
export NODEPS=y
export ADD_C11=y
make check

make do_coverage
