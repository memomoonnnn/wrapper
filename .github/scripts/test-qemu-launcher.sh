#!/usr/bin/env bash
set -euo pipefail
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/qemu/bin"
c++ -std=c++11 -O2 -o "$tmp/launcher" wrapper-lite-qemu.cpp
cat > "$tmp/qemu/bin/qemu-system-x86_64" <<'STUB'
#!/usr/bin/env bash
set -eu
touch "$CHECK_DIR/launched"
[[ " $* " == *"hostfwd=tcp:127.0.0.1:18080-:12340"* ]]
[[ " $* " != *"--login"* ]]
for arg in "$@"; do
  if [[ "$arg" == name=opt/lite_args,file=* ]]; then
    cp "${arg#*=opt/lite_args,file=}" "$CHECK_DIR/guest"
  fi
done
STUB
chmod +x "$tmp/qemu/bin/qemu-system-x86_64"
export CHECK_DIR="$tmp"
unset LITE_QEMU_HOST LITE_QEMU_ACCEL QEMU_BIN HOST_PORT GUEST_PORT LITE_GUEST_HOST LITE_DNS
reject() {
  if "$tmp/launcher" --accel tcg "$@" 2>/dev/null || [[ -e "$tmp/launched" ]]; then
    echo 'unexpected guest launch' >&2; exit 1
  fi
}
reject --login
reject --login=invalid
reject --code-from-file
reject --host 0.0.0.0
reject --host-port 65536
reject --host-port 18080 --proxy http://invalid@localhost
reject --host-port 18080 --dns $'localhost\n--login'
LITE_DNS=10.0.2.3 "$tmp/launcher" --accel tcg --host-port 18080 --login-stdin
printf '%s\n' --login-stdin --dns 10.0.2.3 --base-dir /data --host 0.0.0.0 --port 12340 | cmp - "$tmp/guest"
if compgen -G "$tmp/qemu/.lite-qemu-args*" >/dev/null; then exit 1; fi
