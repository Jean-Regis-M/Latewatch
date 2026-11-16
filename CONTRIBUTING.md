# Contributing

1. Build with the QNX SDP 8.0 environment loaded: `make`. The build uses
   `-Werror`; a change must compile cleanly for both `aarch64le` and `x86_64`.
2. Keep `src/core` free of OS calls and allocation, and add a unit test for any
   behaviour change there.
3. Run the unit tests and `tests/system/scenario.sh` on a QNX target (see
   `scripts/qemu.sh`), with and without the security policy, and include the
   result in the pull request.
4. If a change needs new privileges, regenerate the policy as described in
   [docs/security.md](docs/security.md) rather than widening rules by hand.
5. Do not commit QNX software, images, headers or licence material.

Contributions are accepted under the MIT licence.
