# The in-game updater

The client checks the GitHub release of this repository in the background and
offers an **update** button on the home screen when the published release is
newer than the running build. Clicking it downloads the archive for the
platform, verifies it against the checksum the release API publishes, unpacks
it and puts it in place.

## What is in the box

| File | What it does |
|---|---|
| `src/httpclient.c` | A blocking HTTP/1.1 client over TLS (mbedTLS). Follows redirects, understands `Content-Length` and chunked framing, and streams a download straight to a file while it hashes it. |
| `src/zip.c` | Unpacks the release archive (stored and deflate). Refuses entries that would write outside the destination directory. |
| `src/updater.c` | The background worker: checks the release, decides whether it is newer, downloads, verifies and installs. |
| `src/hud.c` | The **update** button in the sidebar. |
| `src/main.c` | Starts and stops the worker, and the `--updated` flag. |

The updater is deliberately independent of the old `http.c`: that one speaks
plain HTTP only, buffers everything in memory and does not follow redirects,
none of which works with `api.github.com`.

## Which release is "newer"?

The release uses a **rolling tag**: every published release reuses the tag
`release`, and the tag itself points at an old commit. So the tag says nothing
about which build was published.

The updater finds the build in two steps:

1. The release API publishes the release and its assets, each with an
   `updated_at` timestamp. The newest of those is when the release was
   built.
2. The workflow runs are listed, and the completed run of the exact release
   workflow that finished closest to that time is the build the release was
   made from. Its `head_sha` is the commit that was compiled, and the date of
   that commit is when the build was made -- not the moment the run finished,
   which is much later because the assets are uploaded at the end. A failed
   platform job can make the overall run a failure even when the release job
   succeeds, so completed runs are considered rather than only fully
   successful ones. Unrelated workflows are never used as identity guesses.

The running client knows its own commit (`KYROSPADES_COMMIT_SHA`, filled in
by CMake from `git rev-parse HEAD`) and when that commit was made
(`KYROSPADES_COMMIT_TIME`). A client that **is** the published build is never
offered an update. A client that is **newer** than the published release (a
local development build) is never pushed backwards.

When the workflow runs cannot be reached, an identified client does not
automatically install an unverified release: publication time alone cannot
distinguish the same build from a newer one. Timestamp-only comparison remains
available for builds that have no git identity of their own. A previously
verified update remains available through a later network failure, but a
release already known to be installed, older, or the current build never
becomes available merely because a recheck failed.

## The GitHub API rate limit

The API allows **60 unauthenticated requests per hour and address**. The
client therefore

- checks at most every 15 minutes,
- spreads the first check over the first three minutes after the start, so
  that all the clients that start at the same moment do not ask at the same
  moment. The spread is also the phase of the checks that follow, so the
  clients behind one address stay apart,
- remembers the commit of the release, so that the usual check costs a
  single request. The workflow runs and the date of the commit are only
  looked up again when the release itself changed, which means a new
  release was published,
- asks the workflow runs only for the time window around the release, so
  that the run of an old release is still found when many runs happened
  since,
- never repeats a request that failed. A request that is sent again and
  again would use up the limit of everybody behind the same address.

One check costs one request; the first one costs three, because the
identity of the published build has to be found first. Clients behind one
address share the limit of that address, so a busy network can run out of
it. When that happens the check fails, and the game does not offer a new or
unverified update until a later check succeeds.

A failed first check never offers an update. A failed recheck preserves only
an update whose safety was already established; it cannot turn an up-to-date
release into an available one. A lookup of the commit that failed is tried
again with the next check, so that a hiccup of the network does not leave the
client without the identity of the published build.

## Publishing

The release job requires Windows, Linux, macOS, and Android artifacts from the
current workflow run before it publishes. If any of those builds failed, the
rolling release is left alone rather than combining an old platform asset with
newer ones. The iOS artifact is optional because iOS cannot self-install and
uses the release page instead.

## Installing

| Platform | What happens |
|---|---|
| Linux | The archive is unpacked next to the client, the files are replaced (the running binary is replaced by writing a new file and renaming it over the old one, which Linux allows), and the new client is started with `execv`. |
| Windows | The running `client.exe` is renamed out of the way, the new files are copied in, and the new client is started. The old process exits. |
| macOS | A helper waits for the game to exit, replaces the bundle with `ditto`, signs it ad-hoc (`codesign --force --deep --sign -`) and starts it again. |
| Android | The APK is handed to the system installer as a `FileProvider` URI. The user confirms the installation. |
| iOS | An app cannot install another app, and the published build is unsigned. The button opens the release page instead. |

The new client is started with `--updated`, which postpones the next check by
ten minutes so that the release it just installed is not offered again. The
release that was installed is also remembered by its checksum, so it is never
offered a second time.

The worker never ends the game by itself. It asks the main loop to close, so
that the game is taken apart on the thread that is drawing it, and not on the
worker. When the game is closed while the updater is busy, the request is given
up instead of holding the exit up: waiting for the socket, waiting for the
answer and reading the body are all done in short slices, so a transfer that
is not wanted any more is dropped within a slice.

The read timeout of the connection is still the end of a transfer that keeps
stalling with nobody asking for it to stop: a slice that brings nothing ends
the transfer when the timeout has run out, and a server that says nothing at
all cannot hold the worker forever.

The archive is checked before it is unpacked: the number of entries in the
archive directory has to match what the archive says, and the download has to
match the checksum the release API publishes. A build that is only partly
there is refused rather than installed.

## Android needs a stable signing key

The release APK is signed with the keystore from the `ANDROID_KEYSTORE_BASE64`
secret. Without that secret the build falls back to the **debug key**, which
the CI runner generates fresh for every run. Android refuses to install an
update whose signature does not match the installed app, so **the in-game
update only works on Android once the release keystore secrets are set**:

- `ANDROID_KEYSTORE_BASE64`
- `ANDROID_KEYSTORE_PASSWORD`
- `ANDROID_KEY_ALIAS`
- `ANDROID_KEY_PASSWORD`

The app also needs the `REQUEST_INSTALL_PACKAGES` permission, which is
already in the manifest. The user has to allow "install unknown apps" for
KyroSpades once; when the permission is missing, the updater opens the
settings page for it and says so.

## Tests

| Test | What it covers |
|---|---|
| `tests/updater_test.py` | The timestamp parser, the asset matcher, the "is it newer" decision, the memory of the published commit and the request that can be given up. |
| `tests/updater_state_test.py` | The full check state machine: partially successful release identity, failed rechecks, safe handling of unknown identity and preservation of a verified update. |
| `tests/zip_test.py` | Unpacking, the refusal to write outside the destination directory, and the refusal of a damaged archive. |
| `tests/httpclient_test.py` | The framing of a response (length and chunked), redirects, that a failed request is not repeated, and that a transfer can be given up. Needs no network. |
| `tests/updater_install_test.py` | The real install: the running client is replaced and the new one is started with `--updated`. |
| `tests/updater_exit_test.py` | The worker asks the game to close instead of closing it. |
| `tests/updater_sidebar_test.py` | The button only appears on the home screen, and only when there is an update. |
| `tests/updater_live_test.py` | The real API: the release, its checksum, the workflow run, and that the published build is recognised as up to date. Skips when the API rate limit is used up. |
