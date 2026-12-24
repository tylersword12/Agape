# Agape

A desktop message board for 2 to 8 people, for the Hosyond 3.5" ESP32-S3 touchscreen (ES3C35P).
All boards run the same program. Each one checks this repo for a new version every hour.

## 1. Publish a version

1. On github.com, open this repo and choose **Releases > Create a new release**.
2. Under the tag menu, type `v1` and choose to create it. Next time use `v2`, then `v3`: always `v` and a whole number, going up.
3. **Publish release**. After about 5-10 minutes the two `.bin` files appear on the release.

Don't tick "pre-release": the boards ignore those.

## 2. First install (once per board, by USB)

1. Download `agape-first-install.bin` from the newest release.
2. In Chrome or Edge, open https://espressif.github.io/esptool-js/, plug in the board and press **Connect**. If it won't connect, hold BOOT while plugging it in.
3. Set the flash address to `0x0`, choose the file, press **Program**, then unplug and replug the board.
4. Tap **Next** on the screen and it walks you through WiFi, your name, a board number and the secret code, all on the board itself. (**Use a phone** does the same from a phone.) Pick a different board number (1 to 8) but the same secret code on each board.

## Sending notes

Pick **Everyone** or one person next to "To" (with four or more people, tap **Change** for the full list), then tap a quick message, or **Write** to type your own. You can also open the address shown in Settings on a phone on the same WiFi. A person's name appears in the row once their board has been online.

Each board keeps the newest note from each person. If someone sends you two before you look, you see the second.

## Making a change later

Edit the code (mostly `src/main.cpp`) and push to `main`. GitHub checks that it compiles, but the boards don't change yet. When you're happy with it, publish the next release (`v2`, `v3`, ...) and all boards install it within about an hour of the build finishing. **Settings > Check updates** does it right away.

- If the code doesn't compile, the release gets no files and the boards stay as they are.
- If a new version crashes in its first moments, the board returns to the old one and skips the bad one.

## Privacy

This repo is public, so don't put names, WiFi passwords or your secret code in the code. They belong in the setup screen, which saves them only on the board.

Notes travel through a free public message server without encryption. The secret code makes yours hard to find, but don't send anything truly private.

## Credits

Display driver in `include/` by Jason Bolbach (MIT license, included).
