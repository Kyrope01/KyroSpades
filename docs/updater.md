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
   `updated_at` timestamp. The newest of those is when the release was built.
2. The workflow runs are listed, and the successful run that finished closest
   to that time is the build the release was made from. Its `head_sha` is the
   commit that was compiled, and its finishing time is when the build was
   made.

The running client knows its own commit (`KYROSPADES_COMMIT_SHA`, filled in
by CMake from `git rev-parse HEAD`) and when that commit was made
(`KYROSPADES_COMMIT_TIME`). A client that **is** the published build is never
offered an update. A client that is **newer** than the published release (a
local development build) is never pushed backwards.

When the workflow runs cannot be reached, the timestamps alone decide.

## The GitHub API rate limit

The API allows **60 unauthenticated requests per hour and address**. The
client therefore

- checks at most every 15 minutes,
- spreads the first check over the first three minutes after the start, so
  that all the clients that start at the same moment do not ask at the same
  moment,
- remembers the commit of the release, so that the usual check costs a
  single request. The workflow runs are only listed again when the asset
  checksum changes, which means a new release was published.

A check that fails never offers an update.

## Installing

| Platform | What happens |
|---|---|
| Linux | The archive is unpacked next to the client, the files are replaced (the running binary is replaced by writing a new file and renaming it over the old one, which Linux allows), and the new client is started with `execv`. |
| Windows | The running `client.exe` is renamed out of the way, the new files are copied in, and the new client is started. The old process exits. |
| macOS | A helper waits for the game to exit, replaces the bundle with `ditto`, signs it ad-hoc (`codesign --force --deep --sign -`) and starts it again. |
| Android | The APK is handed to the system installer as a `FileProvider` URI. The user confirms the installation. |
| iOS | An app cannot install another app, and the published build is unsigned. The button opens the release page instead. |

The new client is started with `--updated`, which postpones the next check by
ten minutes so that the release it just installed is not offered again.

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
settings page for it.

## Tests

| Test | What it covers |
|---|---|
| `tests/updater_test.py` | The timestamp parser, the asset matcher and the "is it newer" decision. |
| `tests/zip_test.py` | Unpacking, and the refusal to write outside the destination directory. |
| `tests/updater_sidebar_test.py` | The button only appears on the home screen, and only when there is an update. |
| `tests/updater_live_test.py` | The real API: the release, its checksum, the workflow run, and that the published build is recognised as up to date. Skips when the API rate limit is used up. |
