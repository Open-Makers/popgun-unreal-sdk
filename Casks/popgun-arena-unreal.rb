cask "popgun-arena-unreal" do
  version "0.23.0"
  sha256 "5283b2b3d678427448856d54b4b5f7c7e7c5a01beb4e16d6d780e2b7d5b9a049"

  url "https://github.com/Open-Makers/popgun-unreal-sdk/releases/download/v#{version}/popgun-arena-unreal-v#{version}-macos.zip"
  name "PopGun Arena Unreal"
  desc "PopGun Arena standalone Unreal Engine 5 space multiplayer client"
  homepage "https://github.com/Open-Makers/popgun-unreal-sdk"

  depends_on :macos

  app "PopGun Arena Unreal.app"

  postflight_steps do
    run "/usr/bin/xattr",
        args:         ["-dr", "com.apple.quarantine", "{{appdir}}/PopGun Arena Unreal.app"],
        must_succeed: false
  end

  zap trash: "~/Library/Application Support/Godot/app_userdata/PopGun Arena Unreal"

  caveats <<~EOS
    PopGun Arena Unreal is currently ad-hoc signed. If macOS Gatekeeper blocks launch:
      xattr -cr "#{appdir}/PopGun Arena Unreal.app"
    or open System Settings -> Privacy & Security -> Open Anyway.
  EOS
end
