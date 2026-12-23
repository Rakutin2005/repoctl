#!/bin/sh
# Validate a rendered repo with real pacman: arch-validate.sh <repo dir> (needs docker + archlinux image)
set -eu
R=$(cd "$1" && pwd)
docker run --rm -v "$R":/repo:ro archlinux:latest sh -c 'printf "[testrepo]\nSigLevel = Never\nServer = file:///repo/os/\$arch\n" >> /etc/pacman.conf && pacman -Sy --noconfirm && pacman -Ss hello && pacman -S --noconfirm hello && hello && pacman -Fy && pacman -Fl hello'
