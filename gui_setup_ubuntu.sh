#!/usr/bin/env bash
set -e
sudo apt update
sudo apt install -y build-essential cmake ninja-build pkg-config git curl ca-certificates libssl-dev libgtk-4-dev libwebkitgtk-6.0-dev libadwaita-1-dev libjson-glib-dev
