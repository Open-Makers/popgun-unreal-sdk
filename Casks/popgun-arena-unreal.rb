cask "popgun-arena-unreal" do
  version "0.28.1"
  sha256 "82fe9d674ce8225fbb4e4915ca0892cd62e39e3e2449cd51821724445db6b9f3"

  url "https://github.com/Open-Makers/popgun-unreal-sdk/releases/download/v#{version}/popgun-arena-unreal-v#{version}-macos.zip"
  name "PopGun Arena Unreal"
  desc "Standalone Unreal Engine 5 Space Arena multiplayer game powered by PopGun"
  homepage "https://github.com/Open-Makers/popgun-unreal-sdk"

  depends_on :macos

  app "PopGun Arena Unreal.app"

  postflight_steps do
    run "/usr/bin/xattr",
        args:         ["-dr", "com.apple.quarantine", "{{appdir}}/PopGun Arena Unreal.app"],
        must_succeed: false
  end

  zap trash: [
    "~/Library/Application Support/Epic/SpaceArena",
    "~/Library/Logs/SpaceArena",
    "~/Library/Preferences/gg.maxc.popgun.arena.unreal.plist",
    "~/Library/Saved Application State/gg.maxc.popgun.arena.unreal.savedState",
  ]

  caveats <<~EOS
    PopGun Arena Unreal is currently ad-hoc signed. If macOS Gatekeeper blocks launch:
      xattr -cr "#{appdir}/PopGun Arena Unreal.app"
    or open System Settings -> Privacy & Security -> Open Anyway.
  EOS
end
