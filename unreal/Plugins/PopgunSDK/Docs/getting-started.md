# Your First Multiplayer Game in Unreal Engine 5 (Blueprints, Zero C++)

This tutorial takes you from a clean level to a live multiplayer scene using only Blueprints and the `PopgunClient` component from the `PopgunSDK` plugin. You do not need to have used Unreal Editor before.

You will connect to a **hosted PopGun server**, spawn five bots, draw every replicated ship in 3D, and fly yours with the keyboard.

![Live multiplayer session in Unreal Engine 5: your ship, bots, HUD and radar](./images/unreal-03-live-session.webp)

**You need:** Unreal Engine 5.3–5.9 on Windows, macOS or Linux, a C++ toolchain used only once to compile the plugin (Xcode on macOS, Visual Studio 2022 with the *Game development with C++* workload on Windows), and a running PopGun server (space rules) in the PopGun Server Panel. You write no C++.

---

## Step 0 — Get your server address and install the plugin

1. Open your server in the **PopGun Server Panel** → **Overview** → **Connection** and copy the address, written `<YOUR_SERVER_HOST>:<PORT>`. Keep it handy; you will paste it in Step 2.
2. Create or open an Unreal project (Games → **Blank** → **Blueprint**).
3. Download `popgun-unreal-sdk-<version>.zip` from the [latest release](https://github.com/Open-Makers/popgun-unreal-sdk/releases/latest) and unzip it. It contains a `PopgunSDK` folder with the plugin **source** and the prebuilt native network library, but no compiled editor module. Dropping it straight into a project fails with *"Plugin 'PopgunSDK' failed to load because module 'PopgunSDK' could not be found"*. Compile it once with Unreal's own tool (replace the paths with yours):
   ```bash
   # macOS (Linux: same script)
   "<UE_ROOT>/Engine/Build/BatchFiles/RunUAT.sh" BuildPlugin \
     -Plugin="<abs path>/PopgunSDK/PopgunSDK.uplugin" \
     -Package="<abs path>/PopgunSDK-built" -TargetPlatforms=Mac -Rocket
   ```
   On Windows use `RunUAT.bat` and `-TargetPlatforms=Win64`; on Linux `-TargetPlatforms=Linux`. Only the macOS build was verified. Use plain absolute paths (on macOS avoid `/tmp`, which is a symlink and breaks the build). It takes about a minute and produces a folder with `Binaries/` next to `Source/`.
4. Copy that built folder to `<YourProject>/Plugins/PopgunSDK` (create `Plugins` if it is missing). Build it with the same Unreal version you open the project with.
5. macOS only — clear Gatekeeper quarantine, from your project folder:
   ```bash
   xattr -dr com.apple.quarantine Plugins/PopgunSDK
   ```
6. Open the project. In the output log you should see `Loaded popgun_ffi (ABI v2)`.

## Step 1 — Your first 60 seconds in Unreal Editor

Four areas matter in this tutorial:

| Panel | Where | What it is for |
|---|---|---|
| **Viewport** | center | the 3D view of your level |
| **Outliner** | top right | list of everything placed in the level |
| **Details** | bottom right | settings of whatever is selected |
| **Content Drawer** | bottom left (`Ctrl+Space` / `Cmd+Space`) | your project files |

1. Check the plugin: **Edit → Plugins**, search `Popgun`, make sure **PopGun Multiplayer SDK** is ticked (restart if you just ticked it).
2. **File → New Level → Basic → Create**, then save it (`Ctrl+S` / `Cmd+S`).
3. Only if your project already has its own GameMode: **Window → World Settings → GameMode Override = GameModeBase**.

## Step 2 — Create `BP_PopgunConnector` and connect

1. In the **Content Drawer**, right-click → **Blueprint Class** → **Actor**, name it `BP_PopgunConnector`.
2. Drag it into the Viewport, then double-click it to open the Blueprint Editor. If you see a simplified "data only" view, click **Open Full Blueprint Editor**.
3. In the **Components** panel click **+ Add** and choose **Popgun Client**. Select `PopgunClient` in the list.

   ![Blueprint Editor Components panel with PopgunClient selected](./images/unreal-01-components.webp)

4. In **Details → Pop Gun** set:

   | Property | Value |
   |---|---|
   | **Server Address** | the `<YOUR_SERVER_HOST>:<PORT>` you copied in Step 0 |
   | **Rules Name** | `space` |
   | **Player Name** | `PilotOne` (any name) |
   | **Auto Connect** | ✓ |

   The component's built-in default address is only a placeholder. Replace it.

5. Scroll to the bottom of **Details → Events** and click the green **+** next to **On Connected**.

   ![Details panel: Rules Name, Player Name, Auto Connect and the On Connected event button](./images/unreal-02-details-events.webp)

   The screenshot is cropped just below Server Address so that no real address is shown.

6. In the **Event Graph**, wire **On Connected (PopgunClient)** → **Print String** with `Connected to PopGun!`.
7. Click **Compile**, then **Play**. The message appears top-left in the viewport once the connection succeeds.

If nothing prints, see the gotchas at the end.

## Step 3 — Spawn bots and draw every server entity

Extend the graph from `On Connected`:

1. After **Print String**, add **Configure Bots** (target `PopgunClient`): **Count** `5`, **Difficulty** `Medium` (`Easy`, `Medium`, `Hard`).
2. Add **Event Tick** and run:
   **Get Entities** (target `PopgunClient`) → **For Each Loop** → in **Loop Body** call **Draw Debug Sphere**.
3. Right-click the **Array Element** pin → **Break PopgunEntity** and feed:
   - **Center** ← `Position Cm` (already converted to Unreal units, centimeters)
   - **Radius** `300`
   - **Segments** `12`
   - **Line Color** ← **Select Color** driven by `Is Own` (e.g. green for yours, red for others)
4. **Compile** and **Play**. You will see spheres for you, the bots and any other player on the server. Each `Is Bot` entity is a bot.

To see them, make the connector your camera:

1. Add a **Spring Arm** component (set **Target Arm Length** `3000`, **Rotation** Y (pitch) `-30`) and a **Camera** attached to it.
2. On **Event BeginPlay** call **Set View Target with Blend** (**Get Player Controller** `0`, **New View Target** `self`).
3. On **Event Tick**, loop over **Get Entities** and for the entity with `Is Own` checked call **Set Actor Location** with its `Position Cm`, so the camera follows your ship. A radius of `300` for the spheres keeps them visible at this distance.

Other useful `Break PopgunEntity` pins: `Rotation`, `Hp`, `Shield`, `Team`, `Alive`.

## Step 4 — Fly your ship, check ping

The server treats the move vector as the ship's own axes: `+X` forward, `+Y` right, `+Z` up, length clamped to 1. This tutorial never turns the ship, so these axes match the world axes you see.

1. In **Event Tick**, read the keys directly from the player controller, so you do not need **Enable Input**: call **Get Player Controller** `0`, then **Is Input Key Down** for **W, S, D, A, Space, Left Ctrl**.
2. Turn each result into `1` or `0` with **Select Float** (or **Branch**), then build the vector `X = W − S`, `Y = D − A`, `Z = Space − Ctrl`.
3. Pass it through **Get Safe Normal**, then to **Set Space Move World** (target `PopgunClient`). A zero vector means "stop"; the value stays active until you set another, so call this every tick.
4. For a ping readout, call **Get Net Stats** and **Break PopgunNetStats**; print `Rtt Ms` with **Print String** once per second (a **Retriggerable Delay** loop is enough). `Packet Loss` and `Snapshot Hz` are also available.

Press **Play**, **click inside the viewport** so it has keyboard focus, and fly. Open the same server from a second machine to see two human pilots in one world.

---

## Top 3 beginner gotchas

1. **"Data only" Blueprint.** If you see only a short property list and no Components panel, click **Open Full Blueprint Editor**.
2. **GameMode.** In a project with its own GameMode, set **World Settings → GameMode Override** to `GameModeBase`. Otherwise its default pawn may take over input or the camera.
   Also, no keys work until the Play viewport has been clicked.
3. **Module not found / macOS and units.** *"module could not be found"* means the plugin was not compiled (Step 0, item 3). If macOS refuses to load the library, run the `xattr -dr com.apple.quarantine` command from Step 0. Unreal is Z-up, left-handed, in **centimeters** (`1 m = 100 cm`); `Position Cm` is already converted, use **Server To Unreal Position Cm** only for raw server meters.

## Cheat sheet

| I want to… | Blueprint node on `PopgunClient` |
|---|---|
| connect from code | `Connect` / `Connect Configured` |
| check state | `Is Connected`, `Is Connecting`, `Get Status Text` |
| spawn bots | `Configure Bots` |
| read the world | `Get Entities`, `Try Get Local Entity` |
| move (space) | `Set Space Move World`, `Clear Move Input` |
| ping and loss | `Get Net Stats` |
