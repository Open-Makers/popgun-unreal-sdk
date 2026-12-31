cask "rift-of-runes" do
  version "0.27.11"
  sha256 "54f565346d13837427f92eb95e33c003944c300149b2f949385c4bbfb72df65a"

  url "https://github.com/Open-Makers/popgun-unreal-sdk/releases/download/v#{version}/rift-of-runes-v#{version}-macos.zip"
  name "Rift of Runes"
  desc "Standalone Unreal Engine 5 3-lane MOBA powered by PopGun"
  homepage "https://github.com/Open-Makers/popgun-unreal-sdk"

  depends_on :macos

  app "Rift of Runes.app"

  postflight_steps do
    run "/usr/bin/xattr",
        args:         ["-dr", "com.apple.quarantine", "{{appdir}}/Rift of Runes.app"],
        must_succeed: false
  end

  zap trash: [
    "~/Library/Application Support/Epic/MobaArena",
    "~/Library/Logs/MobaArena",
    "~/Library/Preferences/gg.maxc.popgun.rift-of-runes.plist",
    "~/Library/Saved Application State/gg.maxc.popgun.rift-of-runes.savedState",
  ]

  caveats <<~EOS
    Rift of Runes is currently ad-hoc signed. If macOS Gatekeeper blocks launch:
      xattr -cr "#{appdir}/Rift of Runes.app"
    or open System Settings -> Privacy & Security -> Open Anyway.
  EOS
end
