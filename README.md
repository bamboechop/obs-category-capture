# Category Capture

**Change your Twitch category and OBS switches the game it captures.** Choose one or more Game Capture sources, then pair each Twitch category with a game executable once.

[**Download the Windows installer or portable ZIP**](https://github.com/bamboechop/obs-category-capture/releases/latest) · OBS Studio 33 · Windows x64 · Twitch account required

For example, map **Trackmania** to `Trackmania.exe` and **Crysis 3 Remastered** to `Crysis3Remastered.exe`. When you change your Twitch category from Trackmania to Crysis, the plugin updates the selected window on every source you checked. You can keep HDR and SDR sources in sync without changing scenes.

If the game isn't open yet, the plugin waits for it. **The previous game can stay visible and audible** while you wait or if the new category has no mapping.

![Category Capture showing two checked sources targeting Crysis3Remastered.exe in a simulated Twitch session](docs/settings-window.png)

## Install

1. Close OBS and run the file ending in `-installer.exe` from the [latest release](https://github.com/bamboechop/obs-category-capture/releases/latest). The installer is unsigned and requires administrator approval. For portable OBS, follow the [ZIP instructions](#manual-installation-and-removal).
2. In OBS, open **Tools → Category Capture** and choose **Connect Twitch → Sign in**. Authorize the channel you stream to. The public Client ID is prefilled.
3. Open **Properties** for each Game Capture source you want to use. Set the mode to **Capture specific window** and keep executable-based window matching for games with changing titles.
4. In **Category Capture**, check the sources you want to control. All start unchecked.
5. Choose **Map current game**. Select a running window or type the executable filename. Use **Manage mappings → Add** to map another category.
6. Turn on **Automatic switching** and close the window. Switching continues in the background and resumes when OBS starts.

### Managing sources and shortcuts

- Category Capture saves your source selections and the automatic switching setting separately for each scene collection. A checked source updates everywhere you use it, even when that source is hidden.
- Renaming a source keeps it selected. If you replace it, check the new source.
- To pause or resume switching with a shortcut, assign **Category Capture: Toggle automatic switching** in **Settings → Hotkeys**.

### Manual installation and removal

For manual installation, extract the Windows x64 ZIP into `C:\ProgramData\obs-studio\plugins`. The plugin DLL should end up at `C:\ProgramData\obs-studio\plugins\obs-category-capture\obs-category-capture.dll`. For portable OBS, use the `plugins` directory at the root of the portable copy. See the [OBS 33 Windows plugin layout](https://obsproject.com/kb/legacy-plugin-developer-info).

To uninstall an installer build, close OBS and remove **Category Capture for OBS** from Windows Installed apps. Your settings, mappings and local Twitch sign-in remain available for a reinstall. Use **Account → Disconnect** first to clear the saved sign-in.

## What to expect

| Status | Meaning |
| --- | --- |
| Waiting | The mapped executable has no eligible window yet. The plugin checks again every two seconds. |
| Selected | The window has been assigned. A hidden Game Capture source may wait until visible to start capturing. |
| Capturing | OBS reports an active capture for the selected target. |
| Manual | A manual window change takes priority for this source until the category changes. Uncheck and recheck the source to resume immediately. |
| Multiple | Several windows match. Choose the intended one manually in OBS Properties. |
| Wrong mode | Set this source to **Capture specific window**. Other checked sources can still switch. |
| Unmapped or Offline | The plugin leaves the existing window alone. |

The plugin never changes source visibility, scenes, filters, color settings or audio options. Check audio routing if two sources capture the same game. For alternate HDR and SDR sources, show one at a time and test a local recording before going live. OBS may briefly interrupt capture when the target changes.

## Twitch and local data

- The plugin reads the signed-in channel through [Twitch EventSub](https://dev.twitch.tv/docs/eventsub/reference/channel#channel-update) and refreshes the category on startup and reconnection. While offline, Twitch may return the last category. Saved category edits by channel editors can trigger switching.
- Browser sign-in uses [PKCE](https://dev.twitch.tv/docs/authentication/getting-tokens-oauth/#pkce-enhanced-authorization-code-grant-flow) with a temporary loopback listener. A custom Twitch app must be **Public** with the exact redirect URI `http://localhost:17653/callback`. Never enter a client secret. No channel editing scopes or hosted backend are required.
- The OBS module config folder usually lives at `%APPDATA%\obs-studio\plugin_config\obs-category-capture`. It holds `settings.json`, `mappings.json` and Windows DPAPI-protected `twitch.dat`. **Account → Disconnect** removes the local sign-in. To revoke access at Twitch, remove the app in your Twitch account connections.
- **Manage mappings → Export** writes only category IDs, names and executable filenames. Import validates the whole JSON file and asks before replacing your existing list. Mappings apply to all collections. Window titles and the running window list stay on the PC.

## Build and test

Based on the [official OBS plugin template](https://github.com/obsproject/obs-plugintemplate/tree/3e7d7ac3b5342cd7d9b88890b9c70b472d1520fc). The Windows preset uses Visual Studio 2022 x64, Windows SDK 10.0.22621 and CMake 3.28 or newer. OBS and Qt 6 dependencies are pinned in `buildspec.json`. The package uses the OBS 33 plugin layout.

```powershell
cmake --preset windows-x64 -DBUILD_TESTING=ON
cmake --build --preset windows-x64 --config RelWithDebInfo
$qt = (Get-ChildItem .deps -Directory -Filter 'obs-deps-qt6-*-x64' | Select-Object -First 1).FullName
$env:PATH = "$qt\bin;$env:PATH"
$env:QT_PLUGIN_PATH = "$qt\plugins"
ctest --test-dir build_x64 -C RelWithDebInfo --output-on-failure
cmake --install build_x64 --config RelWithDebInfo --prefix dist
.\cmake\windows\build-installer.ps1
```

The installer script uses Inno Setup 7. Pass -Compiler with the full path to ISCC.exe if needed. Use -TestInstall for an isolated install, reinstall and uninstall test.

The test executable uses simulated Twitch responses, a local OAuth callback and a fake OBS host. It needs loopback port 17653 free. The plugin uses Windows Game Capture, WinHTTP and DPAPI.

## Automated Windows builds

Pushes to `main`, `master` and `release/**`, code pull requests and [manual builds](https://github.com/bamboechop/obs-category-capture/actions/workflows/dispatch.yaml) produce a Windows x64 artifact. It contains the installer and the manual installation ZIP. Each build runs CTest, compiles the installer with a pinned copy of Inno Setup, tests installation and reinstallation against the ZIP, then checks that removal preserves unrelated files.

For a draft release, push a numeric tag matching `buildspec.json`, such as `1.0.0`. After the build and formatting checks pass, Actions attaches both packages and SHA-256 checksums to the draft for review.
