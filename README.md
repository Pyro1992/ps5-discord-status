# PS5 Discord Status

Shows the running PS5/PS4 game, or the PC game started with [Playden](https://github.com/leolobato/playden-ps5), as your Discord status, straight from the console. No PC, no HEN.

- Signs in with Discord's own device login (QR code). The permission covers your status only (`sdk.social_layer_presence`). It never uses your account token.
- Does not patch any process.
- Finds the cover by itself, see [Covers](#covers).

## Steam games (Playden)

Works by itself, there is nothing to set up. Playden makes a PS5 title `FAKE78xxx` for each game; the plugin reads its name and Steam app ID from `/data/homebrew/FAKE78xxx`. It only reads these two files and never touches your Steam login.

GOG, Epic, EA and imported games are shown by name with the neutral picture. The Playden launcher itself is not shown.

Tested on a PS5 Slim with firmware 14.23, with the Steam version of Hollow Knight: Silksong. GOG, Epic, EA and imported games were only tested against a simulated console.

## Status

Tested on a PS5 Pro with firmware 14.42 and kstuff: sign-in, status, game changes, covers and staying signed in after restarting the plugin work. Rest mode is not tested on a console yet. Other firmware is not tested.

## Use

1. Send `discord-status.elf` to your payload loader.
2. Open `http://127.0.0.1:8643` in the PS5 browser, or `http://<PS5-IP>:8643` on another device.
3. Scan the QR code and tap **Authorize**.

The login is kept after a restart. To remove it, use **Log out** on the same page or Discord's settings under Authorized Apps.

The page has no password, so keep the PS5 in a trusted network. Data is stored in `/data/discord-status`. `login.json` holds the login, so do not share it.

## Covers

The first match is used:

1. Your own picture from `/data/discord-status/covers.ini`, one line per game: `PPSA12345=https://...`
2. [covers.ini](covers.ini) from this project, for games the store does not know by title ID. The newest list is loaded from GitHub, so additions are welcome.
3. PlayStation Store by title ID: the region of the game first, then GB, US, JP and HK
4. The game's store page
5. A neutral picture

For Playden's Steam games, steps 3 and 4 use Steam's public pictures and store page instead. Own pictures go by Steam app ID, because Playden reuses title IDs: `steam-220=https://...`

For steps 3 and 4 the console asks the public store website once per game, without any login. Found covers are saved in `covers_cache.json`.

If the console cannot reach the store, for example because your DNS blocks it, the block is not bypassed. Discord then gets the cover through [images.weserv.nl](https://images.weserv.nl), which falls back to the neutral picture. To always use this way, create an empty file `/data/discord-status/no-store-lookup`.

## Build

`PS5_PAYLOAD_SDK=/path/to/sdk make`. Needs libcurl, OpenSSL and jansson for PS5. Firmware 14.40/14.42 needs an SDK build from `master`.

## Credits

- [llsc12/SwitchRPC](https://github.com/llsc12/SwitchRPC): the Social SDK approach and the Discord app this uses
- [Project Nayuki](https://www.nayuki.io/page/qr-code-generator-library): QR code generator (MIT)
- [ps5-payload-dev](https://github.com/ps5-payload-dev/sdk): PS5 Payload SDK

## License

GPL-3.0-or-later. `qrcodegen` is MIT. `cacert.pem` is the Mozilla CA list. The release file also contains libcurl, OpenSSL, jansson, libpsl, zstd and zlib under their own licenses.

Not affiliated with Discord or Sony.

Created with help from AI (Claude) to speed up development.
