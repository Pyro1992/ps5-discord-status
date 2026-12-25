# PS5 Discord Status

Shows the running PS5/PS4 game as your Discord status, straight from the console. No PC, no HEN.

- Signs in with Discord's own device login (QR code). The permission covers your status only (`sdk.social_layer_presence`). It never uses your account token.
- Does not patch any process.
- Discord loads the cover from the PlayStation Store. The console does not contact the store.

## Status

Tested on a PS5 Pro with firmware 14.42 and kstuff: sign-in and status work with GTA VI in a short test. Game changes, restarts and rest mode are not tested on a console yet. Other firmware is not tested.

## Use

1. Send `discord-status.elf` to your payload loader.
2. Open `http://127.0.0.1:8643` in the PS5 browser, or `http://<PS5-IP>:8643` on another device.
3. Scan the QR code and tap **Authorize**.

The login is kept after a restart. To remove it, use **Log out** on the same page or Discord's settings under Authorized Apps.

The page has no password, so keep the PS5 in a trusted network. Data is stored in `/data/discord-status`. `login.json` holds the login, so do not share it. Own covers go into `covers.ini` as `PPSA12345=https://...`.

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
