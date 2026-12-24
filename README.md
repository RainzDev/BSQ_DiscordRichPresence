# Discord Rich Presence for Beat Saber on Quest

Display your Beat Saber activity using the Discord app installed on your Quest.

![Discord Rich Presence](cover.png)

## Setup

1. Install Discord on your Quest and sign in.
2. Install `DiscordRichPresence.qmod` with a compatible build of [ModsBeforeFriday](https://mbf.bsquest.xyz/).
3. Open **Mods → Discord Presence** or **Settings → Mod Settings → Discord Rich Presence** in Beat Saber. Check the connection status and use **Reconnect Quest Discord** if needed.

> ![NOTE]
> Please make sure to enable "Discord Visibility" in MBF's Settings. If you're not sure how to enable Discord Visibility, please take a look at this video. https://www.youtube.com/watch?v=kxzAh3u6qJE

Beat Saber needs an Android package-visibility query for `com.discord`. The QMOD declares it through `mbfManifestRequirements`. If the service cannot be found, confirm Discord is installed and your installer supports and applied this requirement.

If the mod shows `READY` but Beat Saber is missing from your profile, check **User Settings → Activity Sharing → Share my activity** on the Discord account signed in on your Quest. Discord also lets you [choose who can see your activity](https://support.discord.com/hc/en-us/articles/7931156448919-Activity-Sharing-on-Discord-FAQ).


## Building

For a full introduction to Quest modding, visit the [BSMG Wiki](https://bsmg.wiki/modding/quest/intro.html).

To build, install [QPM](https://github.com/QuestPackageManager/QPM.CLI/releases/latest), [CMake](https://cmake.org/download/), [Ninja](https://github.com/ninja-build/ninja/releases/latest), the [Android NDK](https://developer.android.com/ndk/downloads), Python 3.10+, PowerShell 7, JDK 21, Android SDK platform 36 and build tools 36.0.0. The helper script reads `JAVA_HOME`/PATH and `ANDROID_HOME` or `ANDROID_SDK_ROOT`; its original Visual Studio Android locations remain Windows fallbacks.

CMake builds the Android helper when missing or outdated and embeds its DEX in the native library.

```sh
qpm ndk resolve
qpm restore
qpm qmod zip
python scripts/inject_mbf_manifest_requirements.py DiscordRichPresence.qmod
```

Run `python3 -m unittest discover -s tests -v` with a C++20 host compiler to test presence transitions and QMOD manifest injection.

## Credits

* [Metalit](https://github.com/Metalit), [Lauriethefish](https://github.com/Lauriethefish), [Fern](https://github.com/Fernthedev), [Bobby Shmurner](https://github.com/BobbyShmurner) for: [this template](https://github.com/Lauriethefish/quest-mod-template)
* [Metalit](https://github.com/Metalit), [Sc2ad](https://github.com/Sc2ad), [zoller27osu](https://github.com/zoller27osu), [jakibaki](https://github.com/jakibaki) for: [beatsaber-hook](https://github.com/QuestPackageManager/beatsaber-hook)
* [Fern](https://github.com/Fernthedev) for: [QPM](https://github.com/QuestPackageManager/QPM.CLI), [bs-cordl](https://github.com/QuestPackageManager/bs-cordl), [paperlog](https://github.com/Fernthedev/paperlog)
