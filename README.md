# PopGun Unreal SDK

Official **Unreal Engine 5.3–5.9** plugin (`PopgunSDK`), Rust FFI core (`crates/sdk-ffi` — `renet` UDP networking, wire protocol, deterministic simulation/prediction, local AI bots, C ABI `v2`), and pure-C++ **SpaceArena** and **MobaArena** (*Rift of Runes*) demo projects.

## Start Here: Build Your First Multiplayer Game in 10 Minutes

Follow the illustrated tutorial: [`unreal/Plugins/PopgunSDK/Docs/getting-started.md`](unreal/Plugins/PopgunSDK/Docs/getting-started.md).

Connect to the hosted server shown in your PopGun Server Panel (`<YOUR_SERVER_HOST>:<PORT>`). The SDK does not run or bundle a game server.

## Quick Install (Prebuilt Release)

1. Download `popgun-unreal-sdk-<version>.zip` and `SHA256SUMS.txt` from [Releases](https://github.com/Open-Makers/popgun-unreal-sdk/releases/latest) and verify checksums below.
2. The release contains the plugin source and the prebuilt native network library, but **no compiled Unreal editor modules** (`Binaries/`). Compile it once with Unreal's `RunUAT BuildPlugin` using the same UE version as your project, as described in [Step 0 of the tutorial](unreal/Plugins/PopgunSDK/Docs/getting-started.md#step-0--get-your-server-address-and-install-the-plugin). Extracting the zip straight into a project fails to load the plugin.
3. Copy the built folder to `<YourProject>/Plugins/PopgunSDK`. On macOS, clear Gatekeeper quarantine if needed:
   ```bash
   xattr -dr com.apple.quarantine Plugins/PopgunSDK
   ```
4. Enable `PopgunSDK` in your `.uproject` or add `"PopgunSDK"` to `PublicDependencyModuleNames`.

### Homebrew Tap (Standalone Space Arena & Rift of Runes on macOS)
```bash
brew tap open-makers/popgun-unreal https://github.com/Open-Makers/popgun-unreal-sdk
brew install --cask rift-of-runes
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

## Running `unreal/SpaceArena` & `unreal/MobaArena`

- **SpaceArena** — Open `unreal/SpaceArena/SpaceArena.uproject` in UE 5.3–5.9. Supports `--server <YOUR_SERVER_HOST>:<PORT>`, `popgun-unreal://<YOUR_SERVER_HOST>:<PORT>`, and `--bots 4`.
- **MobaArena (*Rift of Runes*)** — Open `unreal/MobaArena/MobaArena.uproject` in UE 5.3–5.9 for the 3-lane isometric MOBA sample (`RulesName = "moba"`, RMB movement, Q/W/E/R abilities, B relic shop, minimap, and client-side Fog of War). Supports `--server <YOUR_SERVER_HOST>:<PORT>`, `--name <Hero>`, `--bots 5`, and `--autoconnect`.

## Verification

Every release includes `SHA256SUMS.txt`:
```bash
sha256sum --ignore-missing -c SHA256SUMS.txt
shasum -a 256 --ignore-missing -c SHA256SUMS.txt
```

## License

All source code in this repository is licensed under the **MIT License** (see [`LICENSE`](LICENSE)). Any bundled third-party demo assets follow their adjacent `CREDITS.txt` licenses.
