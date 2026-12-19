#!/bin/bash
set -e

llvm_major="$(make -s llvm-major-version)"

packages=("clang-format-${llvm_major}")
tools=(clang-format)

if [[ "${1:-}" == "--all" || "${1:-}" == "--tidy" ]]; then
  packages+=("clang-tidy-${llvm_major}")
  tools+=(clang-tidy run-clang-tidy clang-apply-replacements)
fi

# https://apt.llvm.org/
curl -fsSL https://apt.llvm.org/llvm.sh -o llvm.sh
chmod +x llvm.sh

sudo ./llvm.sh "$llvm_major"
sudo apt install -y "${packages[@]}"
rm -f llvm.sh

for tool in "${tools[@]}"; do
  sudo update-alternatives --install /usr/bin/"$tool" "$tool" /usr/bin/"$tool"-"$llvm_major" 100
  sudo update-alternatives --set "$tool" /usr/bin/"$tool"-"$llvm_major"
done
