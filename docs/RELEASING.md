# Building a release

## Local builds

`version.h` supplies the runtime markers and Windows file properties. Keep all three macros in sync. The first release is `v0.1.1`. Build from the project root:

1. On a Linux build machine with Vulkan headers, run `make -C frame` (native ARM64 or `aarch64-linux-gnu-gcc`). The output is `frame/dist/libVkLayer_frame_passtrue.so`. `make -C frame test` additionally requires `spirv-val` and SteamVR's shader corpus under `/opt/steamvr/resources/shaders/vulkan`.
2. On Windows with Visual Studio 2022 and the Windows SDK, run `powershell -ExecutionPolicy Bypass -File pc\build.ps1`. This runs the SteamVR DXBC corpus and GPU checks. `-BuildOnly` skips these checks on build machines without SteamVR. Run the [pixel and live checks](TESTING.md) before publishing.
3. With both outputs in their respective `dist` folders, run `python tools/package.py --tag v0.1.1`. For separate machines use targets `frame` and `pc`, collect both archives under `release/`, then run `python tools/package.py manifest --tag v0.1.1`.

| Output in `release/` | Contents |
|---|---|
| `frame-passtrue-frame.tar.gz` | ARM64 library, Vulkan manifest template, install, status and uninstall scripts, license |
| `frame-passtrue-windows.zip` | x64 DLL, install, status, toggle and uninstall scripts, license |
| `SHA256SUMS.txt` | Version and SHA-256 digests of the two archives |

Run `sh tools/test-frame-package.sh` in Linux or Git Bash and `powershell -ExecutionPolicy Bypass -File tools\test-pc-package.ps1` in Windows. These use disposable directories. The Frame test simulates downloads using a temporary signing key and expects both a corrupt archive and a changed manifest to be rejected. The Windows test installs into a mock SteamVR library.

For an offline install, extract the Frame archive in an empty directory on the headset and run `sh ./install.sh` there as the regular user. Delete the extracted directory afterwards. Extract the Windows ZIP and follow the [Windows instructions](../README.md#windows-pc).

## GitHub Releases

The public download commands require a public repository and a published stable release. The root `install.sh` downloads the release public key from `main`, verifies the signed checksums with `ssh-keygen`, verifies the Frame archive, then runs the bundled `frame/install.sh`. The Windows ZIP is listed in the same manifest. A local package build produces unsigned archives for testing.

Before the first release:

1. Create a dedicated Ed25519 signing key outside the checkout. Commit only its one-line OpenSSH public key as `.github/release-signing.pub` on `main`. Configure its matching unencrypted private key as the GitHub Actions repository secret `RELEASE_SIGNING_KEY`. Keep the private key out of Git and restrict who can push release tags.
2. Enable immutable releases in the repository settings. Run the build workflow manually and check both artifacts. The hosted jobs test packaging without distributing Valve shaders.
3. After the local checks pass, push a matching `vMAJOR.MINOR.PATCH` tag. The [release workflow](../.github/workflows/release.yml) checks the version, signs and verifies the manifest, and creates a **draft** with the archives, checksums and signature. Missing signing material stops the draft job.
4. Review the draft, test the exact packaged binaries, and publish it as the latest stable release. Verify that both download links in the README resolve.
