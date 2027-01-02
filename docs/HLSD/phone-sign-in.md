# Phone account sync

**Accounts > Sync accounts** (`src/slic3r/GUI/PhoneSignInDialog.*`) syncs printer-service accounts
between this computer and the Unified Monitor Android app (`companion-android/`) with one QR scan:
the phone gets the computer's accounts and sends back the ones the computer doesn't have. The phone
side is `core/handoff/SignInHandoff.kt` and `ui/add/ComputerSignInScreen.kt`. The iOS app only
receives.

## What is synced

Every saved account of each service that is signed in, not only the active one (`CloudAccountSet`,
see [accounts-tab.md](accounts-tab.md)). `PhoneSignIn::to_phone` and `from_phone` convert between
the saved sign-in and the phone's form.

| Service | Sign-in on the computer | Phone account |
|---|---|---|
| Bambu Lab | tokens and sign-in message of `PhoneSignIn::bambu_session()` (see below) | `BambuAccount` |
| Elegoo | `ElegooCloudAccount` | `ElegooAccount` |
| Creality Cloud | `CrealityCloud::Session`, with the device uid it was made with | `CrealityAccount` |
| Markforged Eiger | access and secret keys | `MarkforgedAccount` |

Model sites (Unlayered, MakerWorld, Nexprint, Thingiverse) keep their sign-ins in page cookies or
in accounts the phone has no client for, so they are not synced. Nor are Anycubic accounts
(`PhoneSignIn::has_phone_client`). Neither are printers on the local network.

Bambu's networking plugin does not expose its tokens. `BBLCloudServiceAgent::change_user` therefore
keeps the session the sign-in page reported in `<data_dir>/bambu_phone_session.bin`, sealed with
`SecretBox` in an owner-only file, and `user_logout` deletes it. The file is read once per run and
kept in memory, because the Accounts tab asks for the session every few seconds and each read would
open the keychain. A Bambu sign-in made before this file existed is listed as "not included" until
the person signs in again.

A Bambu account from the phone signs the plug-in in with a `user_login` message built from its
tokens, like the one the sign-in page reports. The plug-in must be installed, and the account must be
of the region the app is set to.

An account both sides have keeps each side's own sign-in, unless that one ended; then the other side's
replaces it. Elegoo allows one signed-in client per account (its elegoo-link SDK documents this) and
replaces the refresh token on every renewal. So a new Elegoo sign-in on one side, or a renewal there, can
end the other side's. Another sync fixes it. Two separate sign-ins would end each other, so the sync
copies one.

Because a sign-in on the computer may have ended the phone's moments before the scan, the phone asks the
services which of its sign-ins they still accept after it gets the offer and before it shows the lists
(`PrinterHub.endedSignIns`). The last status check can be older than that sign-in. A service that gives no
answer doesn't count as an ended sign-in. The computer learns of them when it lists an account's printers,
which opening the Accounts tab does: `SavedCloudAccount::expired` marks an account whose sign-in the service
refused. The dialog leaves such an account out of the offer and says so, which makes the phone send its own
sign-in to it, and `import_account` replaces an expired sign-in, for the active account and the others alike.

## Transfer

1. The dialog builds the payload `{"v":1,"sync":1,"computer":…,"accounts":[{"service":…},…]}` and starts a
   `PhoneSignIn::Server` on a free TCP port. The port listens on every IPv4 interface, but a
   connection is answered only when it arrives on one of the addresses in the QR code and comes
   from a private (RFC 1918), shared (RFC 6598) or link-local address.
2. The server seals the payload once with a fresh random 32-byte key: AES-256-GCM, 12-byte nonce,
   additional data `unified-signin-v1:<id>`, body `nonce || ciphertext || tag`.
3. The QR code holds `unifiedslicer://signin?v=1&h=<IPv4s>&p=<port>&i=<id>&k=<key>` (base64url
   id of 16 random bytes and key), with only this computer's private addresses, the only ones the
   phone accepts. The key exists only in the QR code and in memory.
4. The phone tries each address with `GET /signin/<id>` and decrypts the body. Any other request
   gets 404. A 128-bit id can't be guessed, so wrong requests never withdraw the offer: that would
   only let any device on the network cancel it.
5. After one complete delivery the payload is wiped and not served again. The dialog shows the
   address of the device that took it, so a delivery to a device other than the person's phone is
   visible.
6. The phone lists what each side would get. When the person confirms, it answers with
   `POST /signin/<id>`: its own payload in the same form, sealed with the same key and the additional
   data `unified-signin-v1:<id>:reply`, so the computer's payload can't be sent back as an answer.
   An answer that doesn't open changes nothing. An empty list says the phone has nothing to send.
7. The dialog adds the accounts (`CloudAccountSet::import_account`), after the same checks as any
   sign-in (`prepare_sign_in`), and lists what it added.
8. The server closes after the answer, three minutes after the last step, or with the dialog. The phone may
   never answer (it can't, or the person left its screen), so the dialog offers a new code from the
   delivery on.

`"sync":1` tells the phone that the computer takes an answer; a computer without it only hands its
accounts over. A phone app that predates the answer ignores it and only receives.

The HTTP is plain because the payload is encrypted and authenticated with a key that never crosses
the network; a wrong id or a tampered body fails on the phone. Nothing is logged except the port.
The phone holds the offer, which it can fetch only once, in memory for as long as its screen is open, a
rotation included. It saves and sends accounts only after the person confirms, and saves the
computer's even when the answer can't be sent. New accounts start ticked; one the
phone already has (same service and user) starts unticked, unless its sign-in ended, and when ticked
keeps its entry and gets the new tokens.

The phone and computer must be on the same local network. On Windows the first offer triggers the
firewall prompt; the dialog says to allow private networks.

The QR scheme is also an Android deep link, so the phone's camera app opens the same screen.
