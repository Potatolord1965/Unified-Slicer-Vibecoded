# Accounts tab

The **Accounts** tab (`src/slic3r/GUI/AccountsPanel.{hpp,cpp}`, last of the built-in main tabs)
lists every service the app signs in to, each as a row with what its account is for and a
**Sign in** button (**Add account** once signed in, for a service that keeps several). Below a
service, joined to it by branch lines in its brand colour, each account signed in to it has a row of
its own with a **Log out** button. A service that holds one account at a time (Snapmaker,
UltiMaker, OrcaCloud) has one such row while it is signed in. It has no sign-in code of its own; each row calls the code that already
owns that account, so signing in here and signing in from the Device tab or a Home model site are
the same action. A copy of the app with its own data folder has its own accounts
([separate-data-folders.md](separate-data-folders.md)).

| Section | Row | Account code |
|---|---|---|
| Printer services | One row per `CloudPrinterProvider` with `has_account()` (Bambu Lab, Elegoo, Creality, Markforged, and any later provider) | The provider's `is_logged_in()`, `account_name()`, `login()`, `logout()`; `is_available()` false shows the reason and an Install button (`install_or_enable()`) |
| Model sites | Unlayered Universe | `ModelSiteView::unlayered_signed_in()` / `unlayered_sign_out()` (device token in the OS credential store). Sign in opens Universe on the Home tab and starts the device hand-off there (`unlayered_start_sign_in()`), since the signed-in page is shown in that view |
| | MakerWorld, Nexprint | The Bambu Lab and Elegoo providers: both sites sign in with those accounts, as in Bambu Studio and ElegooSlicer. Their rows sign in but don't log out: that is done on the service's own account rows |
| | Thingiverse | None the app can see: the site keeps its sign-in in its own page cookies. The row's button opens the site on the Home tab |
| Slicer | OrcaCloud | `GUI_App::is_user_login` / `request_login` / `request_user_logout` with the Orca provider |

## Several accounts of one service

Bambu Lab, Elegoo, Creality and Markforged can each be signed in to several accounts at once. Each
service's own code holds one sign-in at a time, the **active** one, which its own pages use: the
Printer page, the service's model site (MakerWorld, Nexprint) and Bambu's print dialog. The others
stay signed in:

- `CloudAccountSet` (`DeviceHub/CloudAccounts.{hpp,cpp}`) keeps every account the service was signed
  in to, with what it takes to sign in to it again (tokens, API keys), sealed with `SecretBox` in
  `<data_dir>/cloud_accounts/<provider id>.bin`. It learns the active account from the service on
  every look (`sync()`), so a sign-in anywhere in the app is kept, and refreshed tokens are saved.
  `saved()` reads the list without asking the service, for the worker threads that list printers
  and send prints.
- A provider gives the set five hooks: the active account's key and name, its sign-in data, how to
  make saved data the active sign-in, and a local sign-out that leaves the session valid on the
  server (so the account can be switched back to). Bambu's plug-in keeps its tokens to itself, so its
  sign-in data is the `user_login` message its page reported (`PhoneSignIn` keeps it), replayed with
  `change_user`. An optional sixth hook, `changed`, runs whenever the saved accounts change (added,
  removed, renamed, turned on or off, new tokens).
- Each saved account has the user's own name for it (`nickname`, "Work"; empty uses the service's
  name) and an on/off flag. An account that is off stays signed in, but its printers are not listed
  or used anywhere. The last account that is on can't be turned off, and turning off the active
  account makes the next one that is on active.
- `OtherAccountPrinters` lists the printers of the accounts that are not active and are on, each with its own
  token, on a worker thread at most every 30 s; a token the service rejects is refreshed once and the
  new one saved. The Device tab shows them next to the active account's, with an Account column.
- Opening one of those printers makes its account active first (`CloudPrinterProvider::use_account_of`),
  since the Printer page works with the active account.

### Accounts that work at once

For Elegoo, Creality and Markforged the app's own client takes any account's sign-in, so their
accounts all work at the same time (`CloudPrinterProvider::accounts_at_once()`), and the user never
picks one to use:

- The send dialog (`VendorSendBackends.cpp`) lists the printers of every saved account, each marked
  with its account. A printer two accounts share is listed once, with the active account's.
- The print job goes out with the account of the printer chosen: through the service's own store for
  the active account (for Elegoo, `ElegooCloud::instance()`, which keeps the account's single
  messaging login), else with that account's saved sign-in (`ElegooCloud::for_account`, a Creality
  session or an Eiger key pair carried by the job). An Elegoo token refreshed on the way is saved
  back with `CloudAccountSet::update`, because Elegoo rotates refresh tokens. The active account is
  left as it is.
- The send dialog's footer lists every account and has **Add account**.

Opening another account's printer page still makes that account active. Creality and Markforged
jobs carry their sign-in, but an Elegoo print to the old active account that is still uploading at
that moment goes through `ElegooCloud::instance()`, loses its sign-in and fails.

### Bambu

Bambu's network plug-in holds one user, and its print dialog, Printer page and MakerWorld use only
that account. Its accounts still all stay signed in, and the user never picks one: the Device tab
lists every account's printers with their state, and opening one makes its account the plug-in's
(`use_account_of`), so the Printer page and the print dialog then work with that printer. The print
dialog lists the active account's printers only.

With two or more Bambu accounts the Bambu Lab row offers **Keep all live**, which swaps the plug-in
for Open Bambu Networking, built by this project to connect every account that is on at once (see
[bambu-network.md](bambu-network.md)). With it loaded, `accounts_at_once()` and
`opens_any_account()` are true for Bambu: the Printer page and the print dialog reach every account's
printers and opening one never switches the account. The same button then reads **Use Bambu
plug-in** and switches back.

### Ended sign-ins

A service can end a sign-in on its own: the token expired, was revoked, or was renewed by another
device that shares it. `SavedCloudAccount::expired` records that, and `CloudAccountInfo::signed_in` is
what the rows and the Device tab's header show. It is set when the service refuses an account:

- an account that is not active, or any saved account while the service itself is signed out: when
  `OtherAccountPrinters` lists its printers;
- the active account: through the `active_expired` hook (Creality, Anycubic, Markforged), or, for
  Elegoo, whose client signs out at once, by `CloudAccountSet::set_refused` from
  `ElegooCloud::set_sign_in_listener`;
- a service with one account (Snapmaker, UltiMaker) reports it with `sign_in_refused()`.

Bambu Lab and OrcaCloud sign out when their cloud answers 401. Services are only found out when asked,
so the tab asks for every account's printers when it opens and once a minute while it is shown.

Elegoo replaces both tokens on every renewal and then refuses the old ones, so `ElegooCloud::refresh`
makes sure that only one renewal uses a refresh token: calls running side by side share one, and the
tokens another running copy of the app saved are taken over. Tokens that arrive after the account was set
aside go to the saved account. Only a refusal by Elegoo's API signs the account out; a fault, a rate
limit or a block by its firewall does not.

### On this tab and the Device tab

For every service each account's row says it is signed in (or that it is off) and has **Rename**,
**Turn off** / **Turn on** (hidden on the only account that is on) and **Log out**. An account whose
sign-in the service no longer takes stays listed as "Not signed in", with **Sign in** and **Remove**
(see [Ended sign-ins](#ended-sign-ins)). The Device tab's **Accounts** menu only adds accounts and signs out of them; nothing
switches accounts by hand. The Device tab, the send dialogs and the account lists show each account
by its own name when it has one.

**Add account** sets the active account aside, runs the sign-in, and goes back to it when the
sign-in is cancelled. Two things make that sign-in a new account rather than the one set aside:

- The sign-in pages (Bambu Lab's `ZUserLogin`, Elegoo's `ElegooLoginDialog`) keep a
  web session in the web view's cookies, which would sign the account in use straight back in. While
  `CloudAccountSet::adding()` they load through `WebView::LoadUrlSignedOut`, which clears the web
  views' cookies and site storage first. That data is shared by all of the app's web views, so
  sites that keep their own web sign-in (Thingiverse, Snapmaker Space) are signed out of too.
  Creality's sign-in runs in the user's own browser, which the app can't clear: its window tells the
  user to choose another account there (see [creality-cloud.md](creality-cloud.md#sign-in)).
- `ZUserLogin` closes before it reports the sign-in, in an event queued behind it. So `add()`
  decides whether the sign-in was cancelled, and saves the new account, in a call queued after the
  sign-in window closes, and the provider notifies its listeners then.

Logging out of the active account makes the next saved one active.

Sign-ins finish in their own windows, so while the tab is shown it re-reads every row every two
seconds, and also when a provider calls `CloudPrinterProviders::notify_changed`. A row is relaid out
only when its state changed, and the rows are rebuilt when the saved accounts change (never while a
row's button is still running its sign-in window). A change to the provider list rebuilds the rows.

The brand colour of each printer service (`brand_colour()`) marks its row and colours its Sign in
button, the same accent the Device tab's rail uses.

**Sync accounts** in the tab's header shows a QR code that syncs the printer services' accounts with the
Unified Monitor phone app, both ways; see [phone-sign-in.md](phone-sign-in.md).
