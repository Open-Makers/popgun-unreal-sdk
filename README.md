# PopGun Unreal SDK

Official **Unreal Engine 5.3–5.9** plugin (`PopgunSDK`), Rust FFI core (`crates/sdk-ffi` — `renet` UDP networking, wire protocol, deterministic simulation/prediction, local AI bots, C ABI `v2`), and pure-C++ **SpaceArena** demo project.

## Quick Install (Prebuilt Release)

1. Download `popgun-unreal-sdk-v0.23.1.zip` and `SHA256SUMS.txt` from [Releases](https://github.com/Open-Makers/popgun-unreal-sdk/releases/latest) and verify checksums below.
2. Extract `PopgunSDK/` into `<YourProject>/Plugins/PopgunSDK`. On macOS, clear Gatekeeper quarantine if needed:
   ```bash
   xattr -dr com.apple.quarantine Plugins/PopgunSDK
   ```
3. Enable `PopgunSDK` in your `.uproject` or add `"PopgunSDK"` to `PublicDependencyModuleNames`.

### Homebrew Tap (Standalone Space Arena on macOS)
```bash
brew tap open-makers/popgun-unreal https://github.com/Open-Makers/popgun-unreal-sdk
brew install --cask popgun-arena-unreal
```

## Build From Source

Requires Rust stable (`rust-toolchain.toml`):
```bash
cargo test --workspace --locked
./scripts/build-unreal-sdk.sh --release
```
Pass `--universal` on macOS for a fat `arm64` + `x86_64` `libpopgun_ffi.dylib`.

Standalone C11/C++20 ABI tests (no UE5 required):
```bash
cc -std=c11 -Wall -Wextra -Werror -pedantic -Iunreal/Plugins/PopgunSDK/Source/ThirdParty/popgun_ffi/include unreal/tests/abi_c_check.c -o abi_c_check && ./abi_c_check
c++ -std=c++20 -Wall -Wextra -Werror -Iunreal/Plugins/PopgunSDK/Source/ThirdParty/popgun_ffi/include unreal/tests/abi_test.cpp -ldl -o abi_test && ./abi_test target/release/libpopgun_ffi.so
```

## C++ & Blueprint Usage

- `UPopgunClientComponent`: `ServerAddress`, `RulesName`, `Connect`, `SetSpaceMoveWorld`, `SetFpsInput`, `ConfigureBots`, `GetEntities`, `GetNetStats`.
- `UPopgunBlueprintLibrary`: `GetSpaceObstacles` and server-to-Unreal coordinate helpers.
- In `space`, ship orientation is client-visual while server movement uses 3D thrust (`SetSpaceMoveWorld`); in `fps`, full `yaw`/`pitch` is replicated via `SetFpsInput`.

## Running `unreal/SpaceArena`

Open `unreal/SpaceArena/SpaceArena.uproject` in UE 5.3–5.9. Supports `--server 127.0.0.1:7777`, `popgun-unreal://127.0.0.1:7777`, and `--bots 4`.

## Verification

Every release includes `SHA256SUMS.txt`:
```bash
sha256sum --ignore-missing -c SHA256SUMS.txt
shasum -a 256 --ignore-missing -c SHA256SUMS.txt
```

## License

All source code in this repository is licensed under the **MIT License** (see [`LICENSE`](LICENSE)). Any bundled third-party demo assets follow their adjacent `CREDITS.txt` licenses.
